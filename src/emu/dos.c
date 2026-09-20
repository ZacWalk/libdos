// libdos by Zac Walker
//
// The DOS personality. There is no DOS kernel in memory: the MCB chain, the
// PSP and the INT 21h entry points are built by the emulator so that programs
// see exactly the interface they were written against, while file access is
// handed to the host.

#include "dos.h"

#include "command.h"
#include "host-calls.h"
#include "machine-state.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// Programs load above the first 64 KiB. Some EXEPACK-compressed images
// compute a segment below their own load address while unpacking and
// report "Packed file is corrupt" if that calculation goes negative.
enum
{
	// The chain runs from first_mcb_segment, and its last block ends at memory_top_segment: no block lies past it.
	first_mcb_segment = 0x1000,
	memory_top_segment = 0x9fff,
};

enum
{
	error_file_not_found = 0x02,
	error_path_not_found = 0x03,
	error_too_many_files = 0x04,
	error_access_denied = 0x05,
	error_invalid_handle = 0x06,
	error_out_of_memory = 0x08,
	error_bad_format = 0x0b,
	error_invalid_function = 0x01,
	error_no_more_files = 0x12,
	error_file_exists = 0x50,
};

// The text a char array holds: up to its first NUL, or all of it.
static dd_string stored_text(dd_view_u8 storage)
{
	size_t length = 0;
	while (length < storage.len && storage.p[length] != 0)
	{
		++length;
	}
	return dos_string_make(storage.p, length);
}

// Copies text into a char array, cut to fit and NUL-terminated.
static void set_text(dd_slice_u8 out, dd_string text)
{
	dos_string_buf buffer = dos_string_buf_make(out);
	dos_string_buf_add(&buffer, text);
}

static void reset_file(dos_file* file)
{
	memset(file, 0, sizeof *file);
}

static void reset_search(dos_search* search)
{
	memset(search, 0, sizeof *search);
}

// What an open asks the host for: AL's access bits, with the 3 DOS has no meaning for read as reading.
static dos_open_access open_access(uint8_t al)
{
	switch (al & 3)
	{
	case 1: return DOS_OPEN_WRITE;
	case 2: return DOS_OPEN_READ_WRITE;
	default: return DOS_OPEN_READ;
	}
}

// Where a seek counts from: AL, with anything but 1 and 2 counting from the start.
static dos_seek_origin seek_origin(uint8_t al)
{
	switch (al)
	{
	case 1: return DOS_SEEK_CURRENT;
	case 2: return DOS_SEEK_END;
	default: return DOS_SEEK_START;
	}
}

// The state dos_state() gives: zero, but for the values its members start with.
static void power_on_dos_state(dos_state* d)
{
	memset(d, 0, sizeof *d);
	for (size_t i = 0; i < DOS_MAX_FILES; ++i)
	{
		reset_file(&d->files[i]);
	}
	for (size_t i = 0; i < DOS_MAX_SEARCHES; ++i)
	{
		reset_search(&d->searches[i]);
	}
	for (size_t i = 0; i < DOS_MAX_NESTING; ++i)
	{
		d->exec_stack[i].cpu.flags = 0x0202;
		d->exec_stack[i].cpu.segment_override = DOS_SEG_NONE;
	}
	d->current_drive = 2;
	d->switch_char = '/';
	d->config.version_major = 5;
}

static void set_carry(dos_machine* s, bool on)
{
	dos_cpu_set_iret_flag(s, DOS_FLAG_CF, on);
}

static void fail(dos_machine* s, uint8_t code)
{
	dos_cpu_set_ax(&s->cpu, code);
	set_carry(s, true);
}

static void succeed(dos_machine* s)
{
	set_carry(s, false);
}

// The DOS error a host's answer stands for, so a program can tell a missing file from a missing directory or a refusal;
// otherwise for an answer DOS has no closer error for.
static uint8_t host_error(dd_status status, uint8_t otherwise)
{
	if (status == DD_NOT_FOUND)
	{
		return error_file_not_found;
	}
	if (status == DD_NOT_DIRECTORY || status == DD_TOO_LARGE)
	{
		return error_path_not_found;
	}
	if (status == DD_ACCESS_DENIED || status == DD_IS_DIRECTORY || status == DD_EXISTS || status == DD_NOT_EMPTY ||
	    status == DD_REFUSED)
	{
		return error_access_denied;
	}
	return status == DD_LIMIT ? error_too_many_files : otherwise;
}

// As host_error, for a call on path: a file that is missing because its directory is missing is DOS's path not found.
static uint8_t path_error(dos_machine* s, dd_status status, dd_string path, uint8_t otherwise)
{
	const uint8_t code = host_error(status, otherwise);
	if (code != error_file_not_found || !dos_host_present(&s->host) || s->host.directory_exists == NULL)
	{
		return code;
	}
	size_t cut = path.len;
	while (cut > 0 && path.p[cut - 1] != '\\')
	{
		--cut;
	}
	// The root - "C:\" - is always there.
	if (cut <= 3)
	{
		return code;
	}
	return s->host.directory_exists(s->host.ctx, dos_string_sub(path, 0, cut - 1)) ? code : error_path_not_found;
}

// ASCII only, whatever locale the process runs in.
static char upper(char c)
{
	return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

// A block of the chain, as its control block describes it: `size` paragraphs after the control block at `segment`.
typedef struct mcb_block
{
	uint16_t segment;
	uint16_t owner; // the PSP that owns the block, 0 when it is free
	uint16_t size;  // in paragraphs, the control block not counted
	bool last;      // typed Z: the last block of the chain
} mcb_block;

// The chain is read as the processor reads conventional memory: the RAM the machine holds, and FFh where a booted
// machine has none. Every read is below the display window and none has a side effect, so a debugger can walk it.
static uint8_t chain_byte(const dos_machine* s, uint32_t address)
{
	if (address < s->ram_end)
	{
		return s->memory[address];
	}
	return 0xff;
}

static uint16_t chain_word(const dos_machine* s, uint32_t address)
{
	return (uint16_t)(chain_byte(s, address) | (chain_byte(s, address + 1) << 8));
}

// Reads the control block at segment, if the chain holds one there: typed M or Z, inside conventional memory, and
// ending within it - an M block with room left for the control block that follows. Anything else is not a block, so a
// chain a program has damaged ends where the damage is, and every walk over it stays inside memory.
static bool read_mcb(const dos_machine* s, uint32_t segment, mcb_block* out)
{
	if (segment < first_mcb_segment || segment >= memory_top_segment)
	{
		return false;
	}
	const uint32_t at = segment << 4;
	const uint8_t type = chain_byte(s, at);
	if (type != 'M' && type != 'Z')
	{
		return false;
	}
	const uint16_t size = chain_word(s, at + 3);
	const uint32_t end = segment + size + 1u;
	if (end > memory_top_segment || (type == 'M' && end == memory_top_segment))
	{
		return false;
	}
	out->segment = (uint16_t)segment;
	out->owner = chain_word(s, at + 1);
	out->size = size;
	out->last = type == 'Z';
	return true;
}

// The chain from its first block, one block at a time. The walk ends after the Z block, or at the first link that does
// not hold. Each block lies past the one before it, so the walk cannot go round.
typedef struct mcb_walk
{
	const dos_machine* s;
	uint32_t segment; // the control block to read next
	bool more;        // whether the chain may hold a block there
} mcb_walk;

static mcb_walk mcb_walk_start(const dos_machine* s)
{
	return (mcb_walk){.s = s, .segment = s->dos.first_mcb, .more = true};
}

static bool mcb_walk_next(mcb_walk* walk, mcb_block* out)
{
	if (!walk->more || !read_mcb(walk->s, walk->segment, out))
	{
		walk->more = false;
		return false;
	}
	walk->more = !out->last;
	walk->segment = (uint32_t)out->segment + out->size + 1u;
	return true;
}

// The block whose control block is one paragraph below segment, which must be a block of the chain.
static bool find_block(dos_machine* s, uint16_t segment, mcb_block* out)
{
	mcb_walk walk = mcb_walk_start(s);
	while (mcb_walk_next(&walk, out))
	{
		if ((uint32_t)out->segment + 1u == (uint32_t)segment)
		{
			return true;
		}
	}
	return false;
}

// The first free block of at least paragraphs, which is the one DOS gives, and the largest free block, found in one
// walk. The largest is reported whether or not a block fits.
static bool find_free(dos_machine* s, uint16_t paragraphs, mcb_block* fit, uint16_t* largest)
{
	bool found = false;
	*largest = 0;
	mcb_walk walk = mcb_walk_start(s);
	mcb_block b = {0};
	while (mcb_walk_next(&walk, &b))
	{
		if (b.owner != 0)
		{
			continue;
		}
		if (b.size > *largest)
		{
			*largest = b.size;
		}
		if (!found && b.size >= paragraphs)
		{
			*fit = b;
			found = true;
		}
	}
	return found;
}

// Sets the type, owner and size of the control block at segment, and nothing else: a block keeps its name.
static void set_mcb(dos_machine* s, uint16_t segment, bool last, uint16_t owner, uint16_t size)
{
	dos_write8(s, segment, 0, (uint8_t)(last ? 'Z' : 'M'));
	dos_write16(s, segment, 1, owner);
	dos_write16(s, segment, 3, size);
}

// Makes a free block's control block at segment, with its name cleared.
static void new_mcb(dos_machine* s, uint16_t segment, bool last, uint16_t size)
{
	set_mcb(s, segment, last, 0, size);
	for (uint16_t i = 8; i < 16; ++i)
	{
		dos_write8(s, segment, i, 0);
	}
}

// Gives the block at segment, of size paragraphs, its first paragraphs. Whatever is left becomes a free block after
// it, typed as the block was, with a control block of its own: zero paragraphs long when the block was one paragraph
// bigger.
static void split_block(dos_machine* s, uint16_t segment, bool last, uint16_t size, uint16_t paragraphs, uint16_t owner)
{
	if (size > paragraphs)
	{
		new_mcb(s, (uint16_t)(segment + paragraphs + 1u), last, (uint16_t)(size - paragraphs - 1u));
		last = false;
		size = paragraphs;
	}
	set_mcb(s, segment, last, owner, size);
}

// Joins each free block with the free blocks after it, so no two lie side by side.
static void merge_free_blocks(dos_machine* s)
{
	uint32_t segment = s->dos.first_mcb;
	mcb_block b = {0};
	while (read_mcb(s, segment, &b) && !b.last)
	{
		const uint32_t after = (uint32_t)b.segment + b.size + 1u;
		mcb_block next = {0};
		if (b.owner == 0 && read_mcb(s, after, &next) && next.owner == 0)
		{
			set_mcb(s, b.segment, next.last, 0, (uint16_t)(b.size + next.size + 1u));
			continue;
		}
		segment = after;
	}
}

uint16_t dos_alloc(dos_machine* s, uint16_t paragraphs, uint16_t* largest)
{
	merge_free_blocks(s);
	mcb_block fit = {0};
	if (!find_free(s, paragraphs, &fit, largest))
	{
		return 0;
	}
	split_block(s, fit.segment, fit.last, fit.size, paragraphs,
	            (uint16_t)(s->dos.psp_segment != 0 ? s->dos.psp_segment : 0x0008));
	return (uint16_t)(fit.segment + 1);
}

bool dos_free(dos_machine* s, uint16_t segment)
{
	mcb_block b = {0};
	if (!find_block(s, segment, &b))
	{
		return false;
	}
	dos_write16(s, b.segment, 1, 0);
	merge_free_blocks(s);
	return true;
}

bool dos_resize(dos_machine* s, uint16_t segment, uint16_t paragraphs, uint16_t* largest)
{
	mcb_block b = {0};
	if (!find_block(s, segment, &b))
	{
		return false;
	}
	*largest = b.size;
	if (paragraphs == b.size)
	{
		return true;
	}
	if (paragraphs < b.size)
	{
		split_block(s, b.segment, b.last, b.size, paragraphs, b.owner);
		merge_free_blocks(s);
		return true;
	}

	// Growing takes the free block just above, and the last block of the chain has none above it.
	mcb_block next = {0};
	if (b.last || !read_mcb(s, (uint32_t)b.segment + b.size + 1u, &next) || next.owner != 0)
	{
		return false;
	}
	const uint16_t available = (uint16_t)(b.size + next.size + 1u);
	*largest = available;
	if (available < paragraphs)
	{
		return false;
	}
	split_block(s, b.segment, next.last, available, paragraphs, b.owner);
	return true;
}

void dos_free_memory(const dos_machine* s, uint16_t* free_paragraphs, uint16_t* largest)
{
	uint32_t total = 0;
	uint16_t biggest = 0;
	mcb_walk walk = mcb_walk_start(s);
	mcb_block b = {0};
	while (mcb_walk_next(&walk, &b))
	{
		if (b.owner == 0)
		{
			total += b.size;
			if (b.size > biggest)
			{
				biggest = b.size;
			}
		}
	}
	// The blocks lie in conventional memory, each with its control block, so their sizes sum to less than 9000h.
	*free_paragraphs = (uint16_t)total;
	*largest = biggest;
}

dd_string dos_resolve_path(dos_machine* s, dd_string input, dd_slice_u8 out)
{
	// Nothing fits in a zero-size out, and its terminator could not be written.
	if (out.len == 0)
	{
		return dos_string_make(NULL, 0);
	}
	char drive = (char)('A' + s->dos.current_drive);
	dd_string rest = input;
	if (input.len >= 2 && input.p[1] == ':')
	{
		drive = upper((char)input.p[0]);
		rest = dos_string_sub(input, 2, input.len - 2);
	}

	char work[256] = {0};
	size_t length = 0;
	if (rest.len == 0 || (rest.p[0] != '\\' && rest.p[0] != '/'))
	{
		const size_t index = drive >= 'A' && drive <= 'C' ? (size_t)(drive - 'A') : 2;
		const dd_string cwd = stored_text(dd_view_of(s->dos.cwd[index], sizeof s->dos.cwd[index]));
		for (size_t i = 0; i < cwd.len && length < 200; ++i)
		{
			work[length++] = (char)cwd.p[i];
		}
		// The current directory has no trailing backslash, so the relative
		// part needs one; "\GAMES" and "WL.EXE" are "\GAMES\WL.EXE".
		work[length++] = '\\';
	}

	for (size_t i = 0; i < rest.len && length < 200; ++i)
	{
		char c = (char)(rest.p[i] == '/' ? '\\' : rest.p[i]);
		if (c == '\\' && (length == 0 || work[length - 1] == '\\'))
		{
			continue;
		}
		work[length++] = upper(c);
	}
	work[length] = 0;

	// Collapse "." and ".." components. A component is never dropped for its
	// length: a name too long for DOS is cut to 8.3 before it gets here, and
	// losing one silently would turn C:\LONGNAME\FILE into C:\FILE.
	char parts[16][64] = {{0}};
	size_t count = 0;
	size_t start = 0;
	for (size_t i = 0; i <= length; ++i)
	{
		if (work[i] != '\\' && work[i] != 0)
		{
			continue;
		}
		const size_t piece = i - start < 63 ? i - start : 63;
		if (piece > 0)
		{
			char name[64] = {0};
			memcpy(name, work + start, piece);
			if (strcmp(name, "..") == 0)
			{
				if (count > 0)
				{
					--count;
				}
			}
			else if (strcmp(name, ".") != 0 && count < 16)
			{
				memcpy(parts[count++], name, sizeof name);
			}
		}
		start = i + 1;
	}

	dos_string_buf text = dos_string_buf_make(out);
	const uint8_t letter = (uint8_t)drive;
	dos_string_buf_add(&text, dos_string_make(&letter, 1));
	dos_string_buf_add(&text, (dd_string)DD_STR(":"));
	for (size_t i = 0; i < count && text.len < text.cap; ++i)
	{
		dos_string_buf_add(&text, (dd_string)DD_STR("\\"));
		dos_string_buf_add(&text, dd_string_cstr(parts[i]));
	}
	if (count == 0)
	{
		dos_string_buf_add(&text, (dd_string)DD_STR("\\"));
	}
	return dos_string_buf_text(&text);
}

// The handle table of a process lives in its PSP, as on DOS: PSP:32h is
// its size and PSP:34h a far pointer to it, normally PSP:18h. Each byte is
// an index into the system file table, FFh for a closed handle. A size past
// 255 is taken as 255: no handle names more.
static uint32_t handle_table(dos_machine* s, uint16_t psp, uint16_t* size)
{
	const uint16_t stored = dos_read16(s, psp, 0x32);
	*size = stored > 255 ? 255 : stored;
	return dos_linear_address(dos_read16(s, psp, 0x36), dos_read16(s, psp, 0x34));
}

static uint8_t allocated_handle_file(dos_machine* s, uint16_t handle)
{
	uint16_t size = 0;
	const uint32_t table = handle_table(s, s->dos.psp_segment, &size);
	const uint8_t file = handle < size ? dos_mem_read8(s, table + handle) : (uint8_t)DOS_NO_FILE;
	return file < DOS_MAX_FILES && (s->dos.files[file].references > 0 || s->dos.files[file].permanent)
	           ? file
	           : (uint8_t)DOS_NO_FILE;
}

// A free entry of the system file table, in *file: false when every one is in use.
static bool allocate_file(dos_machine* s, uint8_t* file)
{
	for (uint8_t i = 0; i < DOS_MAX_FILES; ++i)
	{
		if (s->dos.files[i].references == 0 && !s->dos.files[i].permanent)
		{
			*file = i;
			return true;
		}
	}
	return false;
}

// The lowest closed handle of the current process, in *handle: false when every one is open.
static bool allocate_handle(dos_machine* s, uint16_t* handle)
{
	uint16_t size = 0;
	const uint32_t table = handle_table(s, s->dos.psp_segment, &size);
	for (uint16_t i = 0; i < size; ++i)
	{
		if (dos_mem_read8(s, table + i) == DOS_NO_FILE)
		{
			*handle = i;
			return true;
		}
	}
	return false;
}

// The three devices DOS opens before any program runs, in the order the
// first PSP's handle table (01 01 01 00 02) refers to them.
static void set_up_standard_handles(dos_machine* s)
{
	for (size_t i = 0; i < DOS_MAX_FILES; ++i)
	{
		reset_file(&s->dos.files[i]);
	}
	static const uint8_t devices[] = {DOS_DEVICE_AUX, DOS_DEVICE_CON, DOS_DEVICE_PRN};
	static const char* const names[] = {"AUX", "CON", "PRN"};
	for (size_t i = 0; i < 3; ++i)
	{
		s->dos.files[i].device = devices[i];
		s->dos.files[i].permanent = true;
		set_text(dd_slice_of(s->dos.files[i].path, sizeof s->dos.files[i].path), dd_string_cstr(names[i]));
	}
}

static void close_handles(dos_machine* s, uint16_t psp)
{
	uint16_t size = 0;
	const uint32_t table = handle_table(s, psp, &size);
	for (uint16_t i = 0; i < size; ++i)
	{
		const uint8_t file = dos_mem_read8(s, table + i);
		if (file == DOS_NO_FILE)
		{
			continue;
		}
		dos_mem_write8(s, table + i, DOS_NO_FILE);
		if (file < DOS_MAX_FILES)
		{
			dos_release_file(s, file);
		}
	}
}

// A child gets every handle its parent has open except those opened with
// bit 7 of the mode set. The entries are shared, so a child that moves a
// file's position moves its parent's too.
static void inherit_handles(dos_machine* s, uint16_t parent, uint16_t child)
{
	uint16_t size = 0;
	const uint32_t from = handle_table(s, parent, &size);
	for (uint16_t i = 0; i < DOS_HANDLES; ++i)
	{
		uint8_t file = i < size ? dos_mem_read8(s, from + i) : (uint8_t)DOS_NO_FILE;
		if (file != DOS_NO_FILE &&
		    (file >= DOS_MAX_FILES || s->dos.files[file].references == 0 || (s->dos.files[file].mode & 0x80) != 0))
		{
			file = DOS_NO_FILE;
		}
		if (file != DOS_NO_FILE)
		{
			++s->dos.files[file].references;
		}
		dos_write8(s, child, (uint16_t)(0x18 + i), file);
	}
	dos_write16(s, child, 0x32, DOS_HANDLES);
	dos_write16(s, child, 0x34, 0x0018);
	dos_write16(s, child, 0x36, child);
}

// DOS reserves these names in every directory and with any extension.
static uint8_t device_named(dd_string path)
{
	size_t start = 0;
	for (size_t i = 0; i < path.len; ++i)
	{
		if (path.p[i] == '\\' || path.p[i] == '/' || path.p[i] == ':')
		{
			start = i + 1;
		}
	}
	char base[9] = {0};
	for (size_t i = 0; i < 8 && start + i < path.len && path.p[start + i] != '.'; ++i)
	{
		base[i] = upper((char)path.p[start + i]);
	}
	if (strcmp(base, "CON") == 0)
	{
		return DOS_DEVICE_CON;
	}
	if (strcmp(base, "NUL") == 0)
	{
		return DOS_DEVICE_NUL;
	}
	if (strcmp(base, "AUX") == 0 || (strncmp(base, "COM", 3) == 0 && base[3] >= '1' && base[3] <= '4' && base[4] == 0))
	{
		return DOS_DEVICE_AUX;
	}
	if (strcmp(base, "PRN") == 0 || (strncmp(base, "LPT", 3) == 0 && base[3] >= '1' && base[3] <= '3' && base[4] == 0))
	{
		return DOS_DEVICE_PRN;
	}
	return DOS_DEVICE_NONE;
}

// DOS keeps eight characters of a name and three of its extension and
// ignores the rest, so LINK's "ramdrive.map -map" is RAMDRIVE.MAP. Applied
// to the last component of the path path holds, NUL-terminated, which a
// program creates, opens or deletes.
static void cut_to_8_3(dd_slice_u8 path)
{
	const size_t length = stored_text(dd_slice_u8_view(path)).len;
	DOS_CHECK(length < path.len);
	size_t name = 0;
	for (size_t i = 0; i < length; ++i)
	{
		if (path.p[i] == '\\' || path.p[i] == '/' || path.p[i] == ':')
		{
			name = i + 1;
		}
	}
	const dd_string last = dos_string_make(path.p + name, length - name);
	if (dd_string_eq(last, (dd_string)DD_STR(".")) || dd_string_eq(last, (dd_string)DD_STR("..")))
	{
		return;
	}
	size_t dot = last.len;
	for (size_t i = 0; i < last.len; ++i)
	{
		if (last.p[i] == '.')
		{
			dot = i;
			break;
		}
	}
	size_t end = length;
	if (dot < last.len && last.len - dot - 1 > 3)
	{
		end = name + dot + 4;
	}
	if (dot > 8)
	{
		// The extension, and the terminator after it, move up to follow the eight characters kept.
		memmove(path.p + name + 8, path.p + name + dot, end - (name + dot));
		end -= dot - 8;
	}
	path.p[end] = 0;
}

static void screen_write(dos_machine* s, uint8_t ch)
{
	dos_vga_write_char(s, s->vga.page, ch, 0x07, s->vga.render_mode != DOS_VGA_RENDER_TEXT);
	if (ch == '\n')
	{
		dos_vga_write_char(s, s->vga.page, '\r', 0x07, false);
	}
}

// What reaches the console device: the host's terminal if it has taken the
// console over, the emulated screen otherwise.
static void console_output(dos_machine* s, uint16_t handle, dd_view_u8 data)
{
	if (dos_host_present(&s->host) && dos_host_console_write(&s->host, handle, data))
	{
		return;
	}
	for (size_t i = 0; i < data.len; ++i)
	{
		screen_write(s, data.p[i]);
	}
}

static void console_write(dos_machine* s, uint8_t ch)
{
	size_t put = 0;
	// The console takes every byte; a standard output closed or failed loses it, as DOS's would.
	(void)dos_write_handle(s, 1, dos_view_u8_make(&ch, 1), &put);
}

// Whether standard input is the console rather than a redirected file or
// device, and the host has not taken the console over.
static bool keyboard_input(dos_machine* s)
{
	const uint8_t file = dos_handle_file(s, 0);
	if (file == DOS_NO_FILE || s->dos.files[file].device != DOS_DEVICE_CON)
	{
		return false;
	}
	return !dos_host_console_owned(&s->host);
}

// The console read paths block. Rather than stalling the machine we rewind
// the caller so the INT instruction runs again on the next step.
static bool console_read(dos_machine* s, uint16_t* key, bool wait)
{
	if (!keyboard_input(s))
	{
		// Redirected input, or the host's: a byte at a time, and ^Z once
		// it runs out, which is what DOS hands a program at end of file.
		uint8_t ch = 0;
		size_t got = 0;
		*key = dos_read_handle(s, 0, dos_slice_u8_make(&ch, 1), &got) && got == 1 ? ch : (uint16_t)0x1a;
		return true;
	}
	if (dos_bios_pop_key(s, key))
	{
		return true;
	}
	if (wait)
	{
		dos_bios_retry_interrupt(s);
	}
	return false;
}

// What DOS's character functions hand a program: a key with no character,
// such as F1 or an arrow, comes back as 0 and then as its scancode on the
// next call, which is how a program reads one.
static bool console_char(dos_machine* s, uint8_t* ch, bool wait)
{
	dos_state* d = &s->dos;
	if (d->extended_pending)
	{
		d->extended_pending = false;
		*ch = d->extended_scancode;
		return true;
	}
	uint16_t key = 0;
	if (!console_read(s, &key, wait))
	{
		return false;
	}
	const uint8_t value = (uint8_t)(key & 0xff);
	*ch = value;
	if (value == 0)
	{
		d->extended_pending = true;
		d->extended_scancode = (uint8_t)(key >> 8);
	}
	return true;
}

// Whether reading the file a handle points at would give a character now,
// which is DOS's input status: a file has one until its end, the emulated
// keyboard when a key is waiting, and a host's console when the host says
// so. NUL, AUX and PRN never have one.
static bool input_ready(dos_machine* s, uint8_t file)
{
	const dos_file* entry = &s->dos.files[file];
	if (entry->device == DOS_DEVICE_NONE)
	{
		if (!dos_host_present(&s->host) || !entry->host_open)
		{
			return false;
		}
		uint32_t at = 0;
		uint32_t end = 0;
		uint32_t back = 0;
		const bool here = s->host.file_seek(s->host.ctx, entry->host_handle, 0, DOS_SEEK_CURRENT, &at) == DD_OK;
		const bool ended = s->host.file_seek(s->host.ctx, entry->host_handle, 0, DOS_SEEK_END, &end) == DD_OK;
		if (here)
		{
			// Back where the program left it; a host that cannot is no worse off than before the question.
			(void)s->host.file_seek(s->host.ctx, entry->host_handle, (int32_t)at, DOS_SEEK_START, &back);
		}
		return here && ended && at < end;
	}
	if (entry->device != DOS_DEVICE_CON)
	{
		return false;
	}
	if (dos_host_console_owned(&s->host))
	{
		return dos_host_console_ready(&s->host);
	}
	uint16_t key = 0;
	return s->dos.extended_pending || dos_bios_peek_key(s, &key);
}

static uint32_t dta_address(dos_machine* s)
{
	return dos_linear_address((uint16_t)(s->dos.dta >> 16), (uint16_t)s->dos.dta);
}

static void store_find_result(dos_machine* s, const dos_file_info* info, uint16_t slot, uint32_t stamp)
{
	// The reserved start of the DTA holds which search this is, as DOS
	// keeps its own search state there.
	const uint32_t dta = dta_address(s);
	dos_mem_write16(s, dta + 0, slot);
	dos_mem_write16(s, dta + 2, (uint16_t)stamp);
	dos_mem_write16(s, dta + 4, (uint16_t)(stamp >> 16));
	dos_mem_write8(s, dta + 21, info->attributes);
	dos_mem_write16(s, dta + 22, info->dos_time);
	dos_mem_write16(s, dta + 24, info->dos_date);
	dos_mem_write16(s, dta + 26, (uint16_t)info->size);
	dos_mem_write16(s, dta + 28, (uint16_t)(info->size >> 16));
	for (uint32_t i = 0; i < 13; ++i)
	{
		dos_mem_write8(s, dta + 30 + i, (uint8_t)info->name[i]);
	}
}

// A program never says it has finished with a directory search - one that
// only wants to know whether a file exists asks for the first match and
// moves on - so the host's searches would run out. A search for one name
// is closed at once; of the rest, the one longest unused makes way for a
// new one.
static uint16_t open_search_slot(dos_machine* s)
{
	dos_state* d = &s->dos;
	uint16_t idle = 0;
	for (uint16_t i = 0; i < DOS_MAX_SEARCHES; ++i)
	{
		if (!d->searches[i].used)
		{
			return i;
		}
		if (d->searches[i].last_used < d->searches[idle].last_used)
		{
			idle = i;
		}
	}
	if (dos_host_present(&s->host))
	{
		s->host.find_close(s->host.ctx, d->searches[idle].host_search);
	}
	reset_search(&d->searches[idle]);
	return idle;
}

// Every program gets its own copy of an environment, as on DOS: the
// NAME=VALUE strings, an empty one to end them, a count of 1 and the
// program's own path - which is where a C runtime finds argv[0]. `source`
// is the block to copy; with none, the embedder's configured environment
// or the default is used. Returns the new block's segment, 0 if there is
// no memory for it.
static uint16_t make_environment(dos_machine* s, uint16_t source, dd_string program_path)
{
	static const char default_strings[] = "COMSPEC=C:\\COMMAND.COM\0PATH=C:\\\0TEMP=C:\\\0PROMPT=$p$g\0";
	uint8_t* strings = s->dos.environment_work;
	size_t count = 0;
	if (source != 0)
	{
		for (uint32_t i = 0; i < 0x8000; ++i)
		{
			const uint8_t ch = dos_read8(s, source, (uint16_t)i);
			if (ch == 0 && (count == 0 || strings[count - 1] == 0))
			{
				break;
			}
			strings[count++] = ch;
		}
	}
	else if (s->dos.config.environment_length > 0)
	{
		count = s->dos.config.environment_length;
		DOS_CHECK(count <= sizeof s->dos.config.environment);
		memcpy(strings, s->dos.config.environment, count);
	}
	else
	{
		count = sizeof(default_strings) - 1;
		memcpy(strings, default_strings, count);
	}
	if (count != 0 && strings[count - 1] != 0)
	{
		strings[count++] = 0;
	}

	const size_t bytes = count + 1 + 2 + program_path.len + 1;
	uint16_t largest = 0;
	const uint16_t segment = dos_alloc(s, (uint16_t)((bytes + 15) / 16), &largest);
	if (segment == 0)
	{
		return 0;
	}

	uint16_t offset = 0;
	for (size_t i = 0; i < count; ++i)
	{
		dos_write8(s, segment, offset++, strings[i]);
	}
	dos_write8(s, segment, offset++, 0); // the empty string that ends them
	dos_write16(s, segment, offset, 1);  // one string follows
	offset = (uint16_t)(offset + 2);
	for (size_t i = 0; i < program_path.len; ++i)
	{
		dos_write8(s, segment, offset++, program_path.p[i]);
	}
	dos_write8(s, segment, offset, 0);
	return segment;
}

static void build_psp(dos_machine* s, uint16_t psp, uint16_t environment, uint16_t top, dd_string command_line)
{
	for (uint16_t i = 0; i < 256; ++i)
	{
		dos_write8(s, psp, i, 0);
	}

	dos_write8(s, psp, 0x00, 0xcd); // INT 20h
	dos_write8(s, psp, 0x01, 0x20);
	dos_write16(s, psp, 0x02, top);
	dos_write8(s, psp, 0x05, 0xcd); // far dispatcher: INT 21h, RETF
	dos_write8(s, psp, 0x06, 0x21);
	dos_write8(s, psp, 0x07, 0xcb);
	// The terminate, Ctrl+C and critical error vectors as they are now, so
	// that whatever the program hooks is put back when it ends.
	for (uint16_t i = 0; i < 3; ++i)
	{
		dos_write16(s, psp, (uint16_t)(0x0a + i * 4), dos_mem_read16(s, (uint32_t)(0x22 + i) * 4));
		dos_write16(s, psp, (uint16_t)(0x0c + i * 4), dos_mem_read16(s, (uint32_t)(0x22 + i) * 4 + 2));
	}
	dos_write16(s, psp, 0x16, psp); // parent PSP
	for (uint16_t i = 0; i < 20; ++i)
	{
		dos_write8(s, psp, (uint16_t)(0x18 + i), DOS_NO_FILE);
	}
	dos_write8(s, psp, 0x18, 0x01);
	dos_write8(s, psp, 0x19, 0x01);
	dos_write8(s, psp, 0x1a, 0x01);
	dos_write8(s, psp, 0x1b, 0x00);
	dos_write8(s, psp, 0x1c, 0x02);
	dos_write16(s, psp, 0x2c, environment);
	dos_write16(s, psp, 0x32, 20);
	dos_write16(s, psp, 0x34, 0x0018);
	dos_write16(s, psp, 0x36, psp);
	dos_write8(s, psp, 0x50, 0xcd);
	dos_write8(s, psp, 0x51, 0x21);
	dos_write8(s, psp, 0x52, 0xcb);
	dos_write8(s, psp, 0x5c, 0x00);
	dos_write8(s, psp, 0x6c, 0x00);

	const size_t length = command_line.len < 126 ? command_line.len : 126;
	dos_write8(s, psp, 0x80, (uint8_t)length);
	for (size_t i = 0; i < length; ++i)
	{
		dos_write8(s, psp, (uint16_t)(0x81 + i), command_line.p[i]);
	}
	dos_write8(s, psp, (uint16_t)(0x81 + length), 0x0d);
}

// Builds a loaded program's PSP and gives it its blocks and its handles.
// PSP:0002 is the end of the program's block - all the memory the program
// was given, which the C runtime sizes its data segment and heap from.
static void finish_psp(dos_machine* s, uint16_t psp, uint16_t environment, uint16_t parent, dd_string command_line)
{
	build_psp(s, psp, environment, (uint16_t)(psp + dos_read16(s, (uint16_t)(psp - 1), 3)), command_line);
	dos_write16(s, (uint16_t)(environment - 1), 1, psp);
	dos_write16(s, (uint16_t)(psp - 1), 1, psp);
	if (parent != 0)
	{
		inherit_handles(s, parent, psp);
	}
	else
	{
		// build_psp's table is 01 01 01 00 02: three handles on CON and
		// one each on AUX and PRN.
		s->dos.files[1].references += 3;
		s->dos.files[0].references += 1;
		s->dos.files[2].references += 1;
	}
}

void dos_close_host_resources(dos_machine* s)
{
	if (dos_host_present(&s->host))
	{
		for (size_t i = 0; i < DOS_MAX_SEARCHES; ++i)
		{
			if (s->dos.searches[i].used)
			{
				s->host.find_close(s->host.ctx, s->dos.searches[i].host_search);
				s->dos.searches[i].used = false;
			}
		}
		for (size_t i = 0; i < DOS_MAX_FILES; ++i)
		{
			dos_file* file = &s->dos.files[i];
			if (file->device == DOS_DEVICE_NONE && file->host_open)
			{
				s->host.file_close(s->host.ctx, file->host_handle);
				// The guest can still close its handles, but they must not refer to a new host's file.
				file->host_open = false;
			}
		}
	}
}

void dos_reset(dos_machine* s)
{
	dos_close_host_resources(s);
	// The current directories and the embedder's settings outlive a reset;
	// everything else starts again.
	char saved_cwd[3][64];
	memcpy(saved_cwd, s->dos.cwd, sizeof saved_cwd);
	const dos_config config = s->dos.config;
	power_on_dos_state(&s->dos);
	memcpy(s->dos.cwd, saved_cwd, sizeof saved_cwd);
	s->dos.config = config;

	s->dos.first_mcb = first_mcb_segment;
	new_mcb(s, first_mcb_segment, true, (uint16_t)(memory_top_segment - first_mcb_segment - 1));
	set_up_standard_handles(s);
	s->dos.dta = 0x80;
}

// Reports why a program would not load, after giving back what it had taken: its block and its environment, where it
// took them (0 where it has none yet).
static bool load_failed(dos_machine* s, uint16_t environment, uint16_t block, dd_error* error, dd_status status,
                        const char* message)
{
	if (block != 0)
	{
		dos_free(s, block);
	}
	if (environment != 0)
	{
		dos_free(s, environment);
	}
	if (error != NULL)
	{
		(void)dd_fail(error, status, dd_string_cstr(message));
	}
	return false;
}

// What an MZ executable's header says, read field by field.
typedef struct mz_header
{
	uint16_t bytes_in_last_block;
	uint16_t blocks;
	uint16_t relocations;
	uint16_t header_paragraphs;
	uint16_t min_alloc;
	uint16_t max_alloc;
	uint16_t initial_ss;
	uint16_t initial_sp;
	uint16_t initial_ip;
	uint16_t initial_cs;
	uint16_t relocation_table;
} mz_header;

// Whether an image starts with MZ, as every executable the loader takes for
// one does.
static bool is_mz(dd_view_u8 image)
{
	dd_reader r = dd_reader_make(image);
	const uint16_t signature = dd_read_u16le(&r);
	return !r.failed && signature == 0x5a4d;
}

// An MZ image's header: false when the image is shorter than the two
// paragraphs the smallest header takes.
static bool read_mz_header(dd_view_u8 image, mz_header* h)
{
	dd_reader r = dd_reader_make(image);
	dd_read_skip(&r, 2); // MZ
	h->bytes_in_last_block = dd_read_u16le(&r);
	h->blocks = dd_read_u16le(&r);
	h->relocations = dd_read_u16le(&r);
	h->header_paragraphs = dd_read_u16le(&r);
	h->min_alloc = dd_read_u16le(&r);
	h->max_alloc = dd_read_u16le(&r);
	h->initial_ss = dd_read_u16le(&r);
	h->initial_sp = dd_read_u16le(&r);
	dd_read_skip(&r, 2); // the checksum, which DOS does not check
	h->initial_ip = dd_read_u16le(&r);
	h->initial_cs = dd_read_u16le(&r);
	h->relocation_table = dd_read_u16le(&r);
	dd_read_skip(&r, 6); // the overlay number, and the rest of the second paragraph
	return !r.failed;
}

// The bytes of the file the header says the program is: its last block
// counted as the header says, and never more than the file holds.
static uint32_t mz_image_length(const mz_header* h, size_t file_length)
{
	uint32_t length = (uint32_t)h->blocks * 512;
	if (h->bytes_in_last_block != 0 && length >= 512)
	{
		length = length - 512 + h->bytes_in_last_block;
	}
	return length > file_length ? (uint32_t)file_length : length;
}

// One relocation entry from the reader at the table: false, with the reader
// failed, for one the file is too short to hold.
static bool read_relocation(dd_reader* table, uint16_t* offset, uint16_t* segment)
{
	*offset = dd_read_u16le(table);
	*segment = dd_read_u16le(table);
	return !table->failed;
}

// The block a program loads into, which DOS gives an executable and a COM file alike. Its base is the PSP and the
// image's paragraphs, and the header asks for at least min_extra more and up to max_extra. A max_extra of FFFFh takes
// the whole of the largest free block; any other value, 0 included, takes base + max_extra, cut to what is free. The
// block is never smaller than base + min_extra, so a minimum the largest free block cannot meet refuses the load rather
// than taking less. As DOS allocates, the block is the first free block that holds the size chosen.
static bool load_block(dos_machine* s, uint32_t base, uint32_t min_extra, uint32_t max_extra, uint16_t* block,
                       uint16_t* paragraphs)
{
	merge_free_blocks(s);
	uint16_t free_paragraphs = 0;
	uint16_t largest = 0;
	dos_free_memory(s, &free_paragraphs, &largest);
	const uint32_t need = base + min_extra;
	if (need > largest)
	{
		return false;
	}
	uint32_t want = max_extra == 0xffffu ? largest : base + max_extra;
	if (want > largest)
	{
		want = largest;
	}
	if (want < need)
	{
		want = need;
	}
	*paragraphs = (uint16_t)want;
	*block = dos_alloc(s, *paragraphs, &largest);
	return *block != 0;
}

// Whether the word at address lies whole within the block of paragraphs at block.
static bool word_in_block(uint32_t address, uint16_t block, uint16_t paragraphs)
{
	const uint32_t start = (uint32_t)block * 16u;
	const uint32_t end = ((uint32_t)block + paragraphs) * 16u;
	return address >= start && address + 2u <= end;
}

// Loads a program image into a fresh block of memory and points the CPU at
// its entry. Used both for the first program and for INT 21h AH=4Bh, where
// `parent` is the PSP the child inherits its handles from.
static bool load_image(dos_machine* s, dd_view_u8 image, dd_string program_path, dd_string command_line,
                       uint16_t environment_source, uint16_t parent, dd_error* error)
{
	if (image.len < 4)
	{
		return load_failed(s, 0, 0, error, DD_MALFORMED, "File is too small to be a DOS program");
	}

	set_text(dd_slice_of(s->dos.program_path, sizeof s->dos.program_path), program_path);

	// The environment gets its own block, as DOS does, so a program can free
	// it and can walk back to it through the PSP.
	const uint16_t environment = make_environment(s, environment_source, program_path);
	if (environment == 0)
	{
		return load_failed(s, 0, 0, error, DD_LIMIT, "Out of memory building the environment");
	}
	s->dos.environment_segment = environment;

	if (is_mz(image))
	{
		mz_header h;
		if (!read_mz_header(image, &h))
		{
			return load_failed(s, environment, 0, error, DD_MALFORMED, "Truncated MZ header");
		}
		const uint32_t image_length = mz_image_length(&h, image.len);
		const uint32_t header_length = (uint32_t)h.header_paragraphs * 16;
		if (header_length > image_length)
		{
			return load_failed(s, environment, 0, error, DD_MALFORMED, "Corrupt MZ header");
		}
		const uint32_t body = image_length - header_length;
		dd_reader program = dd_reader_make(image);
		dd_read_seek(&program, header_length);
		const dd_view_u8 code = dd_read_bytes(&program, body);
		if (program.failed)
		{
			return load_failed(s, environment, 0, error, DD_MALFORMED, "Corrupt MZ header");
		}

		const uint32_t base_paragraphs = 0x10u + ((body + 15u) / 16u);
		uint16_t block = 0;
		uint16_t paragraphs = 0;
		if (!load_block(s, base_paragraphs, h.min_alloc, h.max_alloc, &block, &paragraphs))
		{
			return load_failed(s, environment, 0, error, DD_LIMIT, "Not enough memory to load the program");
		}
		const uint16_t psp = block;
		const uint16_t load = (uint16_t)(psp + 0x10);

		for (uint32_t i = 0; i < code.len; ++i)
		{
			dos_mem_write8(s, dos_linear_address(load, 0) + i, code.p[i]);
		}

		// The entries the file holds are applied; DOS reads no further than
		// the file. Each word must lie in the program's own block: one outside
		// it would change another block's control block, or the vectors.
		dd_reader table = dd_reader_make(image);
		dd_read_seek(&table, h.relocation_table);
		uint16_t offset = 0;
		uint16_t segment = 0;
		for (uint16_t i = 0; i < h.relocations && read_relocation(&table, &offset, &segment); ++i)
		{
			const uint32_t address = dos_linear_address((uint16_t)(load + segment), offset);
			if (!word_in_block(address, block, paragraphs))
			{
				return load_failed(s, environment, block, error, DD_MALFORMED, "Corrupt MZ relocation");
			}
			dos_mem_write16(s, address, (uint16_t)(dos_mem_read16(s, address) + load));
		}

		s->dos.psp_segment = psp;
		s->dos.image_segment = load;
		s->dos.image_bytes = body;
		finish_psp(s, psp, environment, parent, command_line);

		dos_cpu_state* c = &s->cpu;
		dos_cpu_set_cs(c, (uint16_t)(load + h.initial_cs));
		c->ip = h.initial_ip;
		dos_cpu_set_ss(c, (uint16_t)(load + h.initial_ss));
		dos_cpu_set_sp(c, h.initial_sp);
		dos_cpu_set_ds(c, psp);
		dos_cpu_set_es(c, psp);
		s->dos.entry_cs_ip = ((uint32_t)dos_cpu_cs(c) << 16) | c->ip;
		s->dos.entry_ss_sp = ((uint32_t)dos_cpu_ss(c) << 16) | dos_cpu_sp(c);
	}
	else
	{
		if (image.len > 0xff00)
		{
			return load_failed(s, environment, 0, error, DD_MALFORMED, "COM file is larger than a single segment");
		}

		// A COM takes the largest free block, as an executable asking for all of it does, with its stack at the top.
		const uint32_t base_paragraphs = 0x10u + (uint32_t)((image.len + 15u) / 16u);
		uint16_t block = 0;
		uint16_t paragraphs = 0;
		if (!load_block(s, base_paragraphs, 2, 0xffffu, &block, &paragraphs))
		{
			return load_failed(s, environment, 0, error, DD_LIMIT, "Not enough memory to load the program");
		}

		const uint16_t psp = block;
		s->dos.psp_segment = psp;
		s->dos.image_segment = psp;
		s->dos.image_bytes = (uint32_t)image.len;

		for (uint32_t i = 0; i < image.len; ++i)
		{
			dos_mem_write8(s, dos_linear_address(psp, 0x100) + i, image.p[i]);
		}

		finish_psp(s, psp, environment, parent, command_line);

		const uint16_t top_sp = (uint16_t)(paragraphs >= 0x1000 ? 0xfffe : paragraphs * 16 - 2);
		dos_cpu_state* c = &s->cpu;
		dos_cpu_set_cs(c, psp);
		c->ip = 0x100;
		dos_cpu_set_ss(c, psp);
		dos_cpu_set_sp(c, top_sp);
		dos_cpu_set_ds(c, psp);
		dos_cpu_set_es(c, psp);
		dos_write16(s, psp, top_sp, 0x0000); // a RET goes to the INT 20h at PSP:0
		s->dos.entry_cs_ip = ((uint32_t)dos_cpu_cs(c) << 16) | c->ip;
		s->dos.entry_ss_sp = ((uint32_t)dos_cpu_ss(c) << 16) | dos_cpu_sp(c);
	}

	s->dos.dta = ((uint32_t)s->dos.psp_segment << 16) | 0x80;
	dos_cpu_set_ax(&s->cpu, 0);
	dos_cpu_set_bx(&s->cpu, 0);
	dos_cpu_set_cx(&s->cpu, 0xff);
	dos_cpu_set_dx(&s->cpu, s->dos.psp_segment);
	dos_cpu_set_si(&s->cpu, s->cpu.ip);
	dos_cpu_set_di(&s->cpu, dos_cpu_sp(&s->cpu));
	dos_cpu_set_bp(&s->cpu, 0x091c);
	s->cpu.flags = 0x0202;
	return true;
}

bool dos_load_program(dos_machine* s, dd_view_u8 image, dd_string program_path, dd_string command_line, dd_error* error)
{
	dos_reset(s);
	return load_image(s, image, program_path, command_line, 0, 0, error);
}

// Releases every block a process owns, which is what happens when it ends.
static void free_owned_memory(dos_machine* s, uint16_t owner)
{
	mcb_walk walk = mcb_walk_start(s);
	mcb_block b = {0};
	while (mcb_walk_next(&walk, &b))
	{
		if (b.owner == owner)
		{
			dos_write16(s, b.segment, 1, 0);
		}
	}
	merge_free_blocks(s);
}

static void terminate(dos_machine* s, uint8_t code, uint8_t type)
{
	dos_state* d = &s->dos;
	d->return_code = code;
	d->return_type = type;

	// What a process hooked is put back as it was when it started, and
	// unless it stays resident its files are closed and its memory freed:
	// a program that leaves them open or allocated has DOS release them,
	// for its parent or, for the first program, for what the host runs
	// next and MEM at the prompt.
	const uint16_t psp = d->psp_segment;
	for (uint16_t i = 0; i < 3; ++i)
	{
		dos_mem_write16(s, (uint32_t)(0x22 + i) * 4, dos_read16(s, psp, (uint16_t)(0x0a + i * 4)));
		dos_mem_write16(s, (uint32_t)(0x22 + i) * 4 + 2, dos_read16(s, psp, (uint16_t)(0x0c + i * 4)));
	}
	if (type != 3)
	{
		close_handles(s, psp);
		free_owned_memory(s, psp);
	}

	if (d->exec_depth > 0)
	{
		// A child process ending hands control back to its parent rather
		// than to the host.
		const dos_exec_frame* frame = &d->exec_stack[--d->exec_depth];
		s->cpu = frame->cpu;
		d->psp_segment = frame->psp;
		d->dta = frame->dta;
		d->environment_segment = dos_read16(s, frame->psp, 0x2c);
		dos_cpu_set_flag(&s->cpu, DOS_FLAG_CF, false);
		return;
	}

	d->terminated = true;
	s->exited = true;
	s->exit_code = code;
}

// Reads the size reported by file_info. Never pass a partial program to the loader.
dd_status dos_read_program_bytes(const dos_host* host, dd_arena* scratch, dd_string path, size_t size,
                                 dd_view_u8* image)
{
	if (size == 0)
	{
		*image = (dd_view_u8){0};
		return DD_OK;
	}
	uint32_t handle = 0;
	dd_status status = host->file_open(host->ctx, path, DOS_OPEN_READ, &handle);
	if (status != DD_OK)
	{
		return status;
	}

	uint8_t* bytes = dd_arena_alloc_uninit(scratch, size, 1);
	if (bytes == NULL)
	{
		host->file_close(host->ctx, handle);
		return DD_NO_MEMORY;
	}
	size_t total = 0;
	while (total < size)
	{
		size_t got = 0;
		status = host->file_read(host->ctx, handle, dos_slice_u8_make(bytes + total, size - total), &got);
		if (status != DD_OK || got == 0)
		{
			break;
		}
		total += got;
	}
	host->file_close(host->ctx, handle);
	if (status != DD_OK || total != size)
	{
		return status == DD_OK ? DD_TRUNCATED : status;
	}
	*image = dos_view_u8_make(bytes, size);
	return DD_OK;
}

static dd_status read_program_image(dos_machine* s, dd_arena* scratch, dd_string path, dd_view_u8* image)
{
	dos_file_info info = {0};
	if (!dos_host_present(&s->host) || s->host.file_info(s->host.ctx, path, &info) != DD_OK || info.directory ||
	    info.size == 0)
	{
		return DD_NOT_FOUND;
	}
	return dos_read_program_bytes(&s->host, scratch, path, info.size, image);
}

// The name a program is known by, in out, NUL-terminated and cut to fit: "C:\TOOLS\LINK.EXE" is LINK.
static void base_name(dd_string path, dd_slice_u8 out)
{
	size_t start = 0;
	for (size_t i = 0; i < path.len; ++i)
	{
		if (path.p[i] == '\\' || path.p[i] == '/' || path.p[i] == ':')
		{
			start = i + 1;
		}
	}
	size_t end = start;
	while (end < path.len && path.p[end] != '.')
	{
		++end;
	}
	dos_string_buf name = dos_string_buf_make(out);
	for (size_t i = start; i < end; ++i)
	{
		const uint8_t letter = (uint8_t)upper((char)path.p[i]);
		dos_string_buf_add(&name, dos_string_make(&letter, 1));
	}
}

static void place_overlay(dos_machine* s, dd_view_u8 image, uint16_t block_segment, uint16_t block)
{
	const uint16_t segment = dos_read16(s, block_segment, block);
	const uint16_t factor = dos_read16(s, block_segment, (uint16_t)(block + 2));

	// An image too short for an MZ header is copied as it is, as a binary
	// overlay is.
	mz_header h;
	memset(&h, 0, sizeof h);
	const bool is_exe = is_mz(image) && read_mz_header(image, &h);
	uint32_t header = 0;
	uint32_t body = (uint32_t)image.len;
	if (is_exe)
	{
		const uint32_t length = mz_image_length(&h, image.len);
		header = (uint32_t)h.header_paragraphs * 16;
		if (header > length)
		{
			fail(s, error_bad_format);
			return;
		}
		body = length - header;
	}
	dd_reader program = dd_reader_make(image);
	dd_read_seek(&program, header);
	const dd_view_u8 code = dd_read_bytes(&program, body);
	if (program.failed)
	{
		fail(s, error_bad_format);
		return;
	}
	for (uint32_t i = 0; i < code.len; ++i)
	{
		dos_mem_write8(s, dos_linear_address(segment, 0) + i, code.p[i]);
	}
	if (is_exe)
	{
		dd_reader table = dd_reader_make(image);
		dd_read_seek(&table, h.relocation_table);
		uint16_t offset = 0;
		uint16_t target = 0;
		for (uint32_t i = 0; i < h.relocations && read_relocation(&table, &offset, &target); ++i)
		{
			const uint32_t address = dos_linear_address((uint16_t)(segment + target), offset);
			dos_mem_write16(s, address, (uint16_t)(dos_mem_read16(s, address) + factor));
		}
	}
	succeed(s);
}

// INT 21h AH=4Bh AL=03h: load an overlay at a segment the caller owns,
// relocated by the factor it gives, without making it a process.
static void load_overlay(dos_machine* s, dd_string path, uint16_t block_segment, uint16_t block)
{
	dd_arena* scratch = dos_machine_scratch(s);
	const dd_arena_mark mark = dd_arena_save(scratch);
	dd_view_u8 image = {NULL, 0};
	const dd_status read = read_program_image(s, scratch, path, &image);
	if (read == DD_OK)
	{
		place_overlay(s, image, block_segment, block);
	}
	else
	{
		fail(s, read == DD_NO_MEMORY ? error_out_of_memory : error_file_not_found);
	}
	dd_arena_restore(scratch, mark);
}

// INT 21h AH=4Bh.
static void exec(dos_machine* s)
{
	dos_cpu_state* c = &s->cpu;
	dos_state* d = &s->dos;

	char raw[160] = {0};
	const dd_string named = dos_read_string(s, dos_cpu_ds(c), dos_cpu_dx(c), dd_slice_of(raw, sizeof raw), 0);
	if (named.len == 0)
	{
		fail(s, error_file_not_found);
		return;
	}
	char storage[192] = {0};
	const dd_string path = dos_resolve_path(s, named, dd_slice_of(storage, sizeof storage));
	const uint16_t block_segment = dos_cpu_es(c);
	const uint16_t block = dos_cpu_bx(c);

	if (dos_cpu_al(c) == 3)
	{
		load_overlay(s, path, block_segment, block);
		return;
	}
	if (dos_cpu_al(c) != 0)
	{
		fail(s, error_invalid_function);
		return;
	}

	// The command tail comes from the parameter block at ES:BX.
	const uint16_t environment = dos_read16(s, block_segment, block);
	const uint16_t tail_offset = dos_read16(s, block_segment, (uint16_t)(block + 2));
	const uint16_t tail_segment = dos_read16(s, block_segment, (uint16_t)(block + 4));
	const uint8_t length = dos_read8(s, tail_segment, tail_offset);
	char tail_storage[128] = {0};
	dos_string_buf tail_text = dos_string_buf_make(dd_slice_of(tail_storage, sizeof tail_storage));
	for (uint16_t i = 0; i < length && i < tail_text.cap; ++i)
	{
		// A NUL ends the tail, as it always has.
		const uint8_t ch = dos_read8(s, tail_segment, (uint16_t)(tail_offset + 1 + i));
		if (ch == 0)
		{
			break;
		}
		dos_string_buf_add(&tail_text, dos_string_make(&ch, 1));
	}
	const dd_string tail = dos_string_buf_text(&tail_text);

	char name[16] = {0};
	base_name(path, dd_slice_of(name, sizeof name));

	// COMMAND.COM /C is mapped, not run: the line is carried out by the
	// built-in interpreter, which starts any program it names as a child
	// of this caller.
	if (strcmp(name, "COMMAND") == 0)
	{
		uint8_t error = 0;
		switch (dos_command_exec(s, tail, environment, &error))
		{
		case DOS_COMMAND_DONE: succeed(s); return;
		case DOS_COMMAND_STARTED: return;
		case DOS_COMMAND_FAILED: fail(s, error); return;
		case DOS_COMMAND_NOT_A_COMMAND: break; // no /C: the real COMMAND.COM, if there is one
		}
	}

	// A program the host stands in for.
	if (dos_host_present(&s->host))
	{
		char directory[96] = {0};
		dos_string_buf text = dos_string_buf_make(dd_slice_of(directory, sizeof directory));
		const uint8_t letter = (uint8_t)('A' + d->current_drive);
		dos_string_buf_add(&text, dos_string_make(&letter, 1));
		dos_string_buf_add(&text, (dd_string)DD_STR(":"));
		const size_t drive = d->current_drive < 3 ? d->current_drive : 2;
		const dd_string cwd = stored_text(dd_view_of(d->cwd[drive], sizeof d->cwd[drive]));
		dos_string_buf_add(&text, cwd.len != 0 ? cwd : (dd_string)DD_STR("\\"));
		uint8_t code = 0;
		if (dos_host_run_native(&s->host, dd_string_cstr(name), tail, dos_string_buf_text(&text), &code) == DD_OK)
		{
			d->return_code = code;
			d->return_type = 0;
			succeed(s);
			return;
		}
	}

	uint8_t error = 0;
	if (!dos_start_child(s, path, tail, environment, DOS_NO_FILE, DOS_NO_FILE, &error))
	{
		fail(s, error);
	}
}

// Reads a path from the program, resolved into out, and returns it; empty if
// the program named no file. A program that names a file to create, open or
// delete has the name cut to 8.3 first, as DOS cuts it.
static dd_string read_dos_path(dos_machine* s, uint16_t segment, uint16_t offset, bool file_name, dd_slice_u8 out)
{
	char raw[192] = {0};
	if (dos_read_string(s, segment, offset, dd_slice_of(raw, sizeof raw), 0).len == 0)
	{
		return dos_string_make(NULL, 0);
	}
	if (file_name)
	{
		cut_to_8_3(dd_slice_of(raw, sizeof raw));
	}
	return dos_resolve_path(s, stored_text(dd_view_of(raw, sizeof raw)), out);
}

// Whether the host has taken the console over.
static bool host_console(dos_machine* s)
{
	return dos_host_console_owned(&s->host);
}

// Gives a new handle of the current process the system file table entry
// just opened for it, and returns the handle to the program.
static void return_new_handle(dos_machine* s, uint16_t handle, uint8_t file)
{
	// The handle was closed, so it pointed at nothing to release.
	(void)dos_point_handle(s, handle, file);
	dos_cpu_set_ax(&s->cpu, handle);
	succeed(s);
}

static void file_functions(dos_machine* s)
{
	dos_cpu_state* c = &s->cpu;
	dos_state* d = &s->dos;
	char path[192] = {0};

	switch (dos_cpu_ah(c))
	{
	case 0x3c: // create
	case 0x5b: // create new
	case 0x3d: // open
	{
		const bool create = dos_cpu_ah(c) != 0x3d;
		const dd_string name = read_dos_path(s, dos_cpu_ds(c), dos_cpu_dx(c), true, dd_slice_of(path, sizeof path));
		if (name.len == 0)
		{
			fail(s, error_file_not_found);
			return;
		}
		if (dos_cpu_ah(c) == 0x5b && dos_host_present(&s->host) && device_named(name) == DOS_DEVICE_NONE)
		{
			dos_file_info info = {0};
			if (s->host.file_info(s->host.ctx, name, &info) == DD_OK)
			{
				fail(s, error_file_exists);
				return;
			}
		}
		uint16_t handle = 0;
		if (!allocate_handle(s, &handle))
		{
			fail(s, error_too_many_files);
			return;
		}
		const uint8_t attributes = (uint8_t)(dos_cpu_cx(c) & 0x27);
		uint8_t file = DOS_NO_FILE;
		const dd_status opened = create ? dos_open_file(s, name, DOS_OPEN_READ_WRITE, true, false, attributes, &file)
		                                : dos_open_file(s, name, open_access(dos_cpu_al(c)), false, false, 0, &file);
		if (opened != DD_OK)
		{
			fail(s, path_error(s, opened, name, (uint8_t)(create ? error_access_denied : error_file_not_found)));
			return;
		}
		if (!create)
		{
			d->files[file].mode = dos_cpu_al(c);
		}
		return_new_handle(s, handle, file);
		return;
	}

	case 0x3e: // close
	{
		if (allocated_handle_file(s, dos_cpu_bx(c)) == DOS_NO_FILE)
		{
			fail(s, error_invalid_handle);
			return;
		}
		dos_release_file(s, dos_point_handle(s, dos_cpu_bx(c), DOS_NO_FILE));
		succeed(s);
		return;
	}

	case 0x3f: // read
	{
		const uint8_t file = dos_handle_file(s, dos_cpu_bx(c));
		if (file == DOS_NO_FILE)
		{
			fail(s, error_invalid_handle);
			return;
		}
		if (d->files[file].device == DOS_DEVICE_CON && !host_console(s))
		{
			// The emulated keyboard: a key at a time, echoed, and the call
			// repeated until one arrives.
			uint16_t key = 0;
			if (!dos_bios_pop_key(s, &key))
			{
				dos_bios_retry_interrupt(s);
				return;
			}
			const uint8_t ch = (uint8_t)(key & 0xff);
			dos_write8(s, dos_cpu_ds(c), dos_cpu_dx(c), (uint8_t)(ch == 13 ? '\r' : ch));
			console_write(s, ch);
			dos_cpu_set_ax(c, 1);
			succeed(s);
			return;
		}
		uint8_t buffer[4096];
		uint16_t total = 0;
		while (total < dos_cpu_cx(c))
		{
			const size_t want = (size_t)(dos_cpu_cx(c) - total) > sizeof buffer ? sizeof buffer
			                                                                    : (size_t)(dos_cpu_cx(c) - total);
			size_t got = 0;
			if (!dos_read_handle(s, dos_cpu_bx(c), dos_slice_u8_make(buffer, want), &got))
			{
				fail(s, error_access_denied);
				return;
			}
			const dd_view_u8 bytes = dos_view_u8_make(buffer, got);
			for (size_t i = 0; i < bytes.len; ++i)
			{
				dos_mem_write8(s, dos_linear_address(dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + total + i)), bytes.p[i]);
			}
			total = (uint16_t)(total + got);
			if (got < want)
			{
				break;
			}
		}
		dos_cpu_set_ax(c, total);
		succeed(s);
		return;
	}

	case 0x40: // write
	{
		const uint8_t file = dos_handle_file(s, dos_cpu_bx(c));
		if (file == DOS_NO_FILE)
		{
			fail(s, error_invalid_handle);
			return;
		}
		if (dos_cpu_cx(c) == 0)
		{
			// Writing nothing to a file sets its length to the position.
			if (d->files[file].device == DOS_DEVICE_NONE && dos_host_present(&s->host) && d->files[file].host_open)
			{
				// DOS reports nothing when the length stays as it was.
				(void)dos_host_truncate(&s->host, d->files[file].host_handle);
			}
			dos_cpu_set_ax(c, 0);
			succeed(s);
			return;
		}
		uint8_t buffer[4096];
		uint16_t total = 0;
		while (total < dos_cpu_cx(c))
		{
			const size_t want = (size_t)(dos_cpu_cx(c) - total) > sizeof buffer ? sizeof buffer
			                                                                    : (size_t)(dos_cpu_cx(c) - total);
			for (size_t i = 0; i < want; ++i)
			{
				buffer[i] = dos_read8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + total + i));
			}
			size_t put = 0;
			if (!dos_write_handle(s, dos_cpu_bx(c), dos_view_u8_make(buffer, want), &put))
			{
				fail(s, error_access_denied);
				return;
			}
			total = (uint16_t)(total + put);
			if (put < want)
			{
				break;
			}
		}
		dos_cpu_set_ax(c, total);
		succeed(s);
		return;
	}

	case 0x41: // delete
	{
		const dd_string name = read_dos_path(s, dos_cpu_ds(c), dos_cpu_dx(c), true, dd_slice_of(path, sizeof path));
		if (name.len == 0 || !dos_host_present(&s->host))
		{
			fail(s, error_file_not_found);
			return;
		}
		const dd_status deleted = s->host.file_delete(s->host.ctx, name);
		if (deleted != DD_OK)
		{
			fail(s, path_error(s, deleted, name, error_file_not_found));
			return;
		}
		succeed(s);
		return;
	}

	case 0x42: // seek
	{
		const uint8_t file = dos_handle_file(s, dos_cpu_bx(c));
		if (file == DOS_NO_FILE)
		{
			fail(s, error_invalid_handle);
			return;
		}
		if (d->files[file].device != DOS_DEVICE_NONE)
		{
			dos_cpu_set_ax(c, 0);
			dos_cpu_set_dx(c, 0);
			succeed(s);
			return;
		}
		const int32_t offset = (int32_t)(((uint32_t)dos_cpu_cx(c) << 16) | dos_cpu_dx(c));
		uint32_t position = 0;
		if (!dos_host_present(&s->host) || !d->files[file].host_open ||
		    s->host.file_seek(s->host.ctx, d->files[file].host_handle, offset, seek_origin(dos_cpu_al(c)), &position) !=
		        DD_OK)
		{
			fail(s, error_invalid_function);
			return;
		}
		dos_cpu_set_ax(c, (uint16_t)position);
		dos_cpu_set_dx(c, (uint16_t)(position >> 16));
		succeed(s);
		return;
	}

	case 0x43: // get/set attributes
	{
		const dd_string name = read_dos_path(s, dos_cpu_ds(c), dos_cpu_dx(c), true, dd_slice_of(path, sizeof path));
		if (name.len == 0 || !dos_host_present(&s->host))
		{
			fail(s, error_file_not_found);
			return;
		}
		if (dos_cpu_al(c) == 0)
		{
			dos_file_info info = {0};
			if (s->host.file_info(s->host.ctx, name, &info) != DD_OK)
			{
				fail(s, error_file_not_found);
				return;
			}
			dos_cpu_set_cx(c, info.attributes);
			succeed(s);
			return;
		}
		if (s->host.file_set_attributes(s->host.ctx, name, (uint8_t)(dos_cpu_cx(c) & 0xff)) != DD_OK)
		{
			fail(s, error_access_denied);
			return;
		}
		succeed(s);
		return;
	}

	case 0x45: // duplicate handle: a second handle on the same entry
	{
		const uint8_t file = dos_handle_file(s, dos_cpu_bx(c));
		if (file == DOS_NO_FILE)
		{
			fail(s, error_invalid_handle);
			return;
		}
		uint16_t handle = 0;
		if (!allocate_handle(s, &handle))
		{
			fail(s, error_too_many_files);
			return;
		}
		++d->files[file].references;
		return_new_handle(s, handle, file);
		return;
	}

	case 0x46: // force duplicate: CX becomes a second handle on BX's entry
	{
		const uint8_t file = dos_handle_file(s, dos_cpu_bx(c));
		uint16_t size = 0;
		(void)handle_table(s, d->psp_segment, &size);
		if (file == DOS_NO_FILE || dos_cpu_cx(c) >= size)
		{
			fail(s, error_invalid_handle);
			return;
		}
		if (dos_cpu_cx(c) != dos_cpu_bx(c))
		{
			++d->files[file].references;
			dos_release_file(s, dos_point_handle(s, dos_cpu_cx(c), file));
		}
		succeed(s);
		return;
	}

	case 0x47: // get current directory, as DOS gives it: no drive and no leading backslash
	{
		const uint32_t drive = dos_cpu_dl(c) == 0 ? d->current_drive : dos_cpu_dl(c) - 1u;
		const dd_string cwd = stored_text(dd_view_of(d->cwd[drive < 3 ? drive : 2], sizeof d->cwd[0]));
		size_t start = 0;
		while (start < cwd.len && cwd.p[start] == '\\')
		{
			++start;
		}
		uint16_t offset = dos_cpu_si(c);
		for (size_t i = start; i < cwd.len; ++i)
		{
			dos_write8(s, dos_cpu_ds(c), offset++, cwd.p[i]);
		}
		dos_write8(s, dos_cpu_ds(c), offset, 0);
		dos_cpu_set_ax(c, 0x0100);
		succeed(s);
		return;
	}

	case 0x4e: // find first
	{
		char pattern[192] = {0};
		const dd_string wanted = read_dos_path(s, dos_cpu_ds(c), dos_cpu_dx(c), false,
		                                       dd_slice_of(pattern, sizeof pattern));
		if (wanted.len == 0 || !dos_host_present(&s->host))
		{
			fail(s, error_file_not_found);
			return;
		}
		dos_file_info info = {0};
		uint32_t search = 0;
		if (s->host.find_first(s->host.ctx, wanted, (uint8_t)(dos_cpu_cx(c) & 0xff), &search, &info) != DD_OK)
		{
			fail(s, error_file_not_found);
			return;
		}
		if (memchr(wanted.p, '*', wanted.len) == NULL && memchr(wanted.p, '?', wanted.len) == NULL)
		{
			s->host.find_close(s->host.ctx, search);
			store_find_result(s, &info, 0xffff, 0);
		}
		else
		{
			// Only a search that has more to find takes a slot.
			const uint16_t slot = open_search_slot(s);
			d->searches[slot].used = true;
			d->searches[slot].host_search = search;
			d->searches[slot].stamp = ++d->search_stamp;
			d->searches[slot].last_used = d->search_stamp;
			store_find_result(s, &info, slot, d->searches[slot].stamp);
		}
		succeed(s);
		return;
	}

	case 0x4f: // find next
	{
		const uint32_t dta = dta_address(s);
		const uint16_t slot = dos_mem_read16(s, dta);
		const uint32_t stamp = dos_mem_read16(s, dta + 2) | ((uint32_t)dos_mem_read16(s, dta + 4) << 16);
		dos_file_info info = {0};
		if (!dos_host_present(&s->host) || slot >= DOS_MAX_SEARCHES || !d->searches[slot].used ||
		    d->searches[slot].stamp != stamp)
		{
			fail(s, error_no_more_files);
			return;
		}
		if (s->host.find_next(s->host.ctx, d->searches[slot].host_search, &info) != DD_OK)
		{
			reset_search(&d->searches[slot]); // the host closes a search it has finished
			fail(s, error_no_more_files);
			return;
		}
		d->searches[slot].last_used = ++d->search_stamp;
		store_find_result(s, &info, slot, stamp);
		succeed(s);
		return;
	}

	case 0x56: // rename
	{
		char to[192] = {0};
		const dd_string from = read_dos_path(s, dos_cpu_ds(c), dos_cpu_dx(c), true, dd_slice_of(path, sizeof path));
		dd_string target = dos_string_make(NULL, 0);
		if (from.len != 0)
		{
			target = read_dos_path(s, dos_cpu_es(c), dos_cpu_di(c), true, dd_slice_of(to, sizeof to));
		}
		if (target.len == 0 || !dos_host_present(&s->host))
		{
			fail(s, error_file_not_found);
			return;
		}
		const dd_status renamed = s->host.file_rename(s->host.ctx, from, target);
		if (renamed != DD_OK)
		{
			fail(s, path_error(s, renamed, from, error_file_not_found));
			return;
		}
		dos_rename_open_files(s, from, target);
		succeed(s);
		return;
	}

	case 0x57: // get/set file date and time
	{
		const uint8_t file = dos_handle_file(s, dos_cpu_bx(c));
		if (file == DOS_NO_FILE)
		{
			fail(s, error_invalid_handle);
			return;
		}
		if (dos_cpu_al(c) == 0)
		{
			dos_file_info info = {0};
			const dos_file* entry = &d->files[file];
			const dd_string entry_path = stored_text(dd_view_of(entry->path, sizeof entry->path));
			if (entry->device == DOS_DEVICE_NONE && dos_host_present(&s->host) &&
			    s->host.file_info(s->host.ctx, entry_path, &info) == DD_OK)
			{
				dos_cpu_set_cx(c, info.dos_time);
				dos_cpu_set_dx(c, info.dos_date);
			}
			else
			{
				dos_cpu_set_cx(c, 0);
				dos_cpu_set_dx(c, 0);
			}
		}
		succeed(s);
		return;
	}

	default: fail(s, error_invalid_function); return;
	}
}

uint8_t dos_handle_file(dos_machine* s, uint16_t handle)
{
	const uint8_t file = allocated_handle_file(s, handle);
	if (file == DOS_NO_FILE)
	{
		return DOS_NO_FILE;
	}
	const dos_file* entry = &s->dos.files[file];
	return entry->device != DOS_DEVICE_NONE || entry->host_open ? file : (uint8_t)DOS_NO_FILE;
}

uint8_t dos_point_handle(dos_machine* s, uint16_t handle, uint8_t file)
{
	uint16_t size = 0;
	const uint32_t table = handle_table(s, s->dos.psp_segment, &size);
	if (handle >= size)
	{
		return file;
	}
	const uint8_t before = dos_mem_read8(s, table + handle);
	dos_mem_write8(s, table + handle, file < DOS_MAX_FILES ? file : (uint8_t)DOS_NO_FILE);
	return before < DOS_MAX_FILES ? before : (uint8_t)DOS_NO_FILE;
}

void dos_release_file(dos_machine* s, uint8_t file)
{
	if (file >= DOS_MAX_FILES)
	{
		return;
	}
	dos_file* entry = &s->dos.files[file];
	if (entry->references > 0)
	{
		--entry->references;
	}
	if (entry->references > 0 || entry->permanent)
	{
		return;
	}
	if (entry->device == DOS_DEVICE_NONE && entry->host_open && dos_host_present(&s->host))
	{
		s->host.file_close(s->host.ctx, entry->host_handle);
	}
	reset_file(entry);
}

// Opens a file on the host as dos_open_file asks: created, opened, or for appending opened to read and write - then as
// asked, then created - and left at its end, over a ^Z that ends it. The host's answer to the last way tried.
static dd_status open_on_host(dos_machine* s, dd_string path, dos_open_access access, bool create, bool append,
                              uint8_t attributes, uint32_t* handle)
{
	const dos_host* h = &s->host;
	// Appending reads the last byte, so the file is opened for both.
	dd_status status = create ? h->file_create(h->ctx, path, attributes, handle)
	                          : h->file_open(h->ctx, path, append ? DOS_OPEN_READ_WRITE : access, handle);
	if (status != DD_OK && append)
	{
		status = h->file_open(h->ctx, path, access, handle);
	}
	if (status != DD_OK && append)
	{
		status = h->file_create(h->ctx, path, attributes, handle);
	}
	if (status != DD_OK)
	{
		return status;
	}
	if (append)
	{
		// As COMMAND.COM's >> does, the new text goes over a ^Z that ends the file - COPY leaves one - rather than after
		// it. A host that cannot seek leaves the file where it opened it.
		uint32_t end = 0;
		uint32_t at = 0;
		uint8_t last = 0;
		size_t got = 0;
		if (h->file_seek(h->ctx, *handle, 0, DOS_SEEK_END, &end) == DD_OK && end > 0 &&
		    h->file_seek(h->ctx, *handle, (int32_t)(end - 1), DOS_SEEK_START, &at) == DD_OK && at == end - 1 &&
		    h->file_read(h->ctx, *handle, dd_slice_u8_make(&last, 1), &got) == DD_OK && got == 1 && last == 0x1a)
		{
			(void)h->file_seek(h->ctx, *handle, (int32_t)(end - 1), DOS_SEEK_START, &at);
		}
		else
		{
			(void)h->file_seek(h->ctx, *handle, 0, DOS_SEEK_END, &at);
		}
	}
	return DD_OK;
}

dd_status dos_open_file(dos_machine* s, dd_string path, dos_open_access access, bool create, bool append,
                        uint8_t attributes, uint8_t* file)
{
	uint8_t slot = DOS_NO_FILE;
	if (!allocate_file(s, &slot))
	{
		return DD_LIMIT;
	}
	dos_file* entry = &s->dos.files[slot];
	reset_file(entry);
	const uint8_t device = device_named(path);
	if (device == DOS_DEVICE_NONE)
	{
		uint32_t handle = 0;
		if (!dos_host_present(&s->host))
		{
			return DD_UNSUPPORTED;
		}
		const dd_status status = open_on_host(s, path, access, create, append, attributes, &handle);
		if (status != DD_OK)
		{
			return status;
		}
		entry->host_handle = handle;
		entry->host_open = true;
	}
	entry->device = device;
	entry->mode = (uint8_t)access;
	entry->references = 1;
	set_text(dd_slice_of(entry->path, sizeof entry->path), path);
	*file = slot;
	return DD_OK;
}

void dos_rename_open_files(dos_machine* s, dd_string from, dd_string to)
{
	if (from.len == 0)
	{
		return;
	}
	for (size_t i = 0; i < DOS_MAX_FILES; ++i)
	{
		dos_file* entry = &s->dos.files[i];
		if (entry->references == 0 || entry->device != DOS_DEVICE_NONE)
		{
			continue;
		}
		const dd_string name = stored_text(dd_view_of(entry->path, sizeof entry->path));
		if (name.len < from.len)
		{
			continue;
		}
		bool same = true;
		for (size_t j = 0; same && j < from.len; ++j)
		{
			same = upper((char)name.p[j]) == upper((char)from.p[j]);
		}
		if (!same || (name.len > from.len && name.p[from.len] != '\\'))
		{
			continue;
		}
		char renamed[sizeof entry->path] = {0};
		dos_string_buf text = dos_string_buf_make(dd_slice_of(renamed, sizeof renamed));
		dos_string_buf_add(&text, to);
		dos_string_buf_add(&text, dos_string_sub(name, from.len, name.len - from.len));
		set_text(dd_slice_of(entry->path, sizeof entry->path), stored_text(dd_view_of(renamed, sizeof renamed)));
	}
}

bool dos_read_handle(dos_machine* s, uint16_t handle, dd_slice_u8 data, size_t* count)
{
	const uint8_t file = dos_handle_file(s, handle);
	if (file == DOS_NO_FILE)
	{
		return false;
	}
	const dos_file* entry = &s->dos.files[file];
	switch (entry->device)
	{
	case DOS_DEVICE_NONE:
	{
		size_t got = 0;
		if (!dos_host_present(&s->host) || !entry->host_open ||
		    s->host.file_read(s->host.ctx, entry->host_handle, data, &got) != DD_OK)
		{
			return false;
		}
		*count = got;
		return true;
	}
	case DOS_DEVICE_CON:
	{
		size_t got = 0;
		*count = dos_host_present(&s->host) && dos_host_console_read(&s->host, data, &got) == DD_OK ? got : 0;
		return true;
	}
	default: *count = 0; return true; // NUL, AUX and PRN have nothing to read
	}
}

bool dos_write_handle(dos_machine* s, uint16_t handle, dd_view_u8 data, size_t* count)
{
	const uint8_t file = dos_handle_file(s, handle);
	if (file == DOS_NO_FILE)
	{
		return false;
	}
	const dos_file* entry = &s->dos.files[file];
	switch (entry->device)
	{
	case DOS_DEVICE_NONE:
	{
		if (!dos_host_present(&s->host) || !entry->host_open)
		{
			return false;
		}
		size_t total = 0;
		while (total < data.len)
		{
			size_t put = 0;
			if (s->host.file_write(s->host.ctx, entry->host_handle, dos_view_u8_from(data, total), &put) != DD_OK)
			{
				// What was written before the failure counts, as DOS counts it; a failure with nothing written fails.
				*count = total;
				return total > 0;
			}
			if (put == 0)
			{
				break;
			}
			total += put;
		}
		*count = total;
		return true;
	}
	case DOS_DEVICE_CON:
		console_output(s, handle, data);
		*count = data.len;
		return true;
	default: *count = data.len; return true; // NUL, AUX and PRN take everything
	}
}

// The body of dos_start_child, given the scratch its program image is read into.
static bool start_child(dos_machine* s, dd_arena* scratch, dd_string path, dd_string tail, uint16_t environment,
                        uint8_t input, uint8_t output, uint8_t* error)
{
	dos_state* d = &s->dos;
	dd_view_u8 image = {NULL, 0};
	const dd_status read = read_program_image(s, scratch, path, &image);
	if (read != DD_OK)
	{
		*error = read == DD_NO_MEMORY ? error_out_of_memory : error_file_not_found;
		return false;
	}

	// Remember where the parent has to carry on. The IRET frame the INT
	// pushed is unwound here, so the parent resumes after its own call. If
	// the child will not load, the CPU goes back to how the INT left it, so
	// the failure returns through that frame like any other.
	const dos_cpu_state caller = s->cpu;
	dos_exec_frame* frame = &d->exec_stack[d->exec_depth];
	frame->cpu = s->cpu;
	frame->psp = d->psp_segment;
	frame->dta = d->dta;
	const uint32_t stack = dos_linear_address(dos_cpu_ss(&s->cpu), dos_cpu_sp(&s->cpu));
	frame->cpu.ip = dos_mem_read16(s, stack);
	dos_cpu_set_cs(&frame->cpu, dos_mem_read16(s, stack + 2));
	frame->cpu.flags = (uint16_t)(dos_mem_read16(s, stack + 4) & ~DOS_FLAG_CF);
	dos_cpu_set_sp(&frame->cpu, (uint16_t)(dos_cpu_sp(&s->cpu) + 6));

	const uint16_t parent = d->psp_segment;
	const uint16_t source = environment != 0 ? environment : dos_read16(s, parent, 0x2c);
	dd_error failure = {DD_OK, {0}};
	if (!load_image(s, image, path, tail, source, parent, &failure))
	{
		s->cpu = caller;
		d->psp_segment = parent;
		d->dta = frame->dta;
		d->environment_segment = dos_read16(s, parent, 0x2c);
		*error = (uint8_t)(failure.status == DD_LIMIT ? error_out_of_memory : error_bad_format);
		return false;
	}

	dos_write16(s, d->psp_segment, 0x16, parent);
	if (input != DOS_NO_FILE)
	{
		dos_release_file(s, dos_point_handle(s, 0, input));
	}
	if (output != DOS_NO_FILE)
	{
		dos_release_file(s, dos_point_handle(s, 1, output));
	}
	++d->exec_depth;
	return true;
}

bool dos_start_child(dos_machine* s, dd_string path, dd_string tail, uint16_t environment, uint8_t input,
                     uint8_t output, uint8_t* error)
{
	if (s->dos.exec_depth >= DOS_MAX_NESTING)
	{
		*error = error_out_of_memory;
		return false;
	}
	dd_arena* scratch = dos_machine_scratch(s);
	const dd_arena_mark mark = dd_arena_save(scratch);
	const bool started = start_child(s, scratch, path, tail, environment, input, output, error);
	dd_arena_restore(scratch, mark);
	return started;
}

uint32_t dos_environment_length(dos_machine* s, uint16_t environment, uint16_t offset)
{
	uint32_t length = 0;
	while (length < 0xffffu - offset && dos_read8(s, environment, (uint16_t)(offset + length)) != 0)
	{
		++length;
	}
	return length;
}

bool dos_environment_value(dos_machine* s, uint16_t environment, dd_string name, dd_slice_u8 out, dd_string* value)
{
	if (environment == 0)
	{
		environment = dos_read16(s, s->dos.psp_segment, 0x2c);
	}
	if (environment == 0)
	{
		return false;
	}
	uint16_t offset = 0;
	while (offset < 0x7f00)
	{
		const uint32_t length = dos_environment_length(s, environment, offset);
		if (length == 0)
		{
			break;
		}
		bool match = length > name.len && dos_read8(s, environment, (uint16_t)(offset + name.len)) == '=';
		for (size_t i = 0; match && i < name.len; ++i)
		{
			match = upper((char)dos_read8(s, environment, (uint16_t)(offset + i))) == upper((char)name.p[i]);
		}
		if (match)
		{
			const size_t count = length - name.len - 1;
			if (count > out.len)
			{
				return false;
			}
			for (size_t i = 0; i < count; ++i)
			{
				out.p[i] = dos_read8(s, environment, (uint16_t)(offset + name.len + 1 + i));
			}
			*value = dos_string_make(out.p, count);
			return true;
		}
		offset = (uint16_t)(offset + length + 1);
	}
	return false;
}

// The state of an FCB name parse: where the next character of the string is, and what the parse writes to the FCB.
typedef struct fcb_cursor
{
	dos_machine* s;
	uint16_t ds;     // the segment the string is in
	uint16_t es;     // the segment the FCB is in
	uint16_t source; // the offset of the next character of the string
	uint16_t fcb;    // the offset of the FCB
	uint8_t result;  // what AL comes back as
} fcb_cursor;

static uint8_t fcb_at(const fcb_cursor* p, uint16_t ahead)
{
	return dos_read8(p->s, p->ds, (uint16_t)(p->source + ahead));
}

static void fcb_put(const fcb_cursor* p, uint16_t offset, uint8_t value)
{
	dos_write8(p->s, p->es, (uint16_t)(p->fcb + offset), value);
}

static bool fcb_ends_name(uint8_t ch)
{
	return ch <= ' ' || strchr(".\"/\\[]:<|>+=;,", ch) != NULL;
}

static void fcb_blanks(fcb_cursor* p)
{
	while (fcb_at(p, 0) == ' ' || fcb_at(p, 0) == '\t')
	{
		++p->source;
	}
}

// The characters up to the next that ends a name, into a field of `width`:
// '*' fills the rest with '?', and what does not fit is passed over. With
// nothing given, an optional field is left alone.
static void fcb_field(fcb_cursor* p, uint16_t offset, uint16_t width, bool optional)
{
	if (optional && fcb_ends_name(fcb_at(p, 0)))
	{
		return;
	}
	uint16_t position = 0;
	for (; !fcb_ends_name(fcb_at(p, 0)); ++p->source)
	{
		const uint8_t ch = fcb_at(p, 0);
		if (position == width)
		{
			continue;
		}
		if (ch == '*' || ch == '?')
		{
			p->result = (uint8_t)(p->result | 1);
		}
		if (ch == '*')
		{
			while (position < width)
			{
				fcb_put(p, (uint16_t)(offset + position++), '?');
			}
		}
		else
		{
			fcb_put(p, (uint16_t)(offset + position++), (uint8_t)upper((char)ch));
		}
	}
	while (position < width)
	{
		fcb_put(p, (uint16_t)(offset + position++), ' ');
	}
}

// Parse a filename into an FCB, as DOS's MakeFcb does. Blanks and
// tabs before the name are always passed over, and with AL bit 0 one
// separator among them too. Bits 1-3 keep the drive, name or
// extension the FCB already holds when the string gives none; a name
// or extension that is given is padded with blanks. AL comes back 1
// if there were wildcards, FFh for a bad drive letter.
static void parse_fcb_name(dos_machine* s)
{
	dos_cpu_state* c = &s->cpu;
	const uint8_t flags = dos_cpu_al(c);
	fcb_cursor p = {s, dos_cpu_ds(c), dos_cpu_es(c), dos_cpu_si(c), dos_cpu_di(c), 0};

	if ((flags & 2) == 0)
	{
		fcb_put(&p, 0, 0);
	}
	if ((flags & 4) == 0)
	{
		for (uint16_t i = 1; i <= 8; ++i)
		{
			fcb_put(&p, i, ' ');
		}
	}
	if ((flags & 8) == 0)
	{
		for (uint16_t i = 9; i <= 11; ++i)
		{
			fcb_put(&p, i, ' ');
		}
	}
	for (uint16_t i = 12; i < 16; ++i)
	{
		fcb_put(&p, i, 0);
	}

	fcb_blanks(&p);
	if ((flags & 1) != 0 && strchr(":<|>+=;,", fcb_at(&p, 0)) != NULL && fcb_at(&p, 0) != 0)
	{
		++p.source;
		fcb_blanks(&p);
	}
	if (!fcb_ends_name(fcb_at(&p, 0)) && fcb_at(&p, 1) == ':')
	{
		const uint8_t drive = (uint8_t)upper((char)fcb_at(&p, 0));
		if (drive < 'A' || drive > 'Z')
		{
			p.result = 0xff;
		}
		fcb_put(&p, 0, (uint8_t)(drive - '@'));
		p.source = (uint16_t)(p.source + 2);
	}
	fcb_field(&p, 1, 8, true);
	if (fcb_at(&p, 0) == '.')
	{
		++p.source;
		fcb_field(&p, 9, 3, false);
	}
	dos_cpu_set_al(c, p.result);
	dos_cpu_set_si(c, p.source);
}

bool dos_interrupt(dos_machine* s, uint8_t vector)
{
	dos_cpu_state* c = &s->cpu;
	dos_state* d = &s->dos;

	if (vector == 0x20)
	{
		terminate(s, 0, 0);
		return true;
	}
	if (vector == 0x27)
	{
		terminate(s, 0, 3);
		return true;
	}
	if (vector == 0x28)
	{
		return true; // DOS idle
	}
	if (vector == 0x2a)
	{
		dos_cpu_set_ah(c, 0); // no network
		return true;
	}
	if (vector == 0x2f)
	{
		// AX=122Eh is how DOS 4's message retriever asks for the system's
		// message tables. There are none, so a request for one gets an empty
		// table and a program falls back on its own messages.
		if (dos_cpu_ax(c) == 0x122e)
		{
			if ((dos_cpu_dl(c) & 1) == 0)
			{
				dos_cpu_set_es(c, DOS_CALLBACK_SEGMENT);
				dos_cpu_set_di(c, 0x0300);
			}
			return true;
		}
		dos_cpu_set_al(c, 0); // no multiplex handler installed
		return true;
	}
	if (vector != 0x21)
	{
		return false;
	}

	switch (dos_cpu_ah(c))
	{
	case 0x00: terminate(s, 0, 0); return true;

	case 0x01:
	case 0x07:
	case 0x08:
	{
		const bool second_half = d->extended_pending;
		uint8_t ch = 0;
		if (!console_char(s, &ch, true))
		{
			return true;
		}
		dos_cpu_set_al(c, ch);
		// Neither half of an extended key is a character to echo.
		if (dos_cpu_ah(c) == 0x01 && ch != 0 && !second_half)
		{
			console_write(s, ch);
		}
		return true;
	}

	case 0x02:
		console_write(s, dos_cpu_dl(c));
		dos_cpu_set_al(c, dos_cpu_dl(c));
		return true;

	case 0x03: dos_cpu_set_al(c, 0); return true;

	case 0x04:
	case 0x05: return true;

	case 0x06:
		if (dos_cpu_dl(c) == 0xff)
		{
			// Only a character already waiting is taken: at the end of a
			// redirected file, or with none typed, there is nothing.
			const uint8_t file = dos_handle_file(s, 0);
			uint8_t ch = 0;
			if (file == DOS_NO_FILE || !input_ready(s, file) || !console_char(s, &ch, false))
			{
				dos_cpu_set_iret_flag(s, DOS_FLAG_ZF, true);
				dos_cpu_set_al(c, 0);
				return true;
			}
			dos_cpu_set_iret_flag(s, DOS_FLAG_ZF, false);
			dos_cpu_set_al(c, ch);
			return true;
		}
		console_write(s, dos_cpu_dl(c));
		dos_cpu_set_al(c, dos_cpu_dl(c));
		return true;

	case 0x09:
	{
		uint8_t chunk[256];
		uint32_t offset = 0;
		while (offset < 0x10000u)
		{
			size_t length = 0;
			bool done = false;
			while (length < sizeof chunk && offset < 0x10000u)
			{
				const uint8_t ch = dos_read8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + offset));
				if (ch == '$')
				{
					done = true;
					break;
				}
				chunk[length++] = ch;
				++offset;
			}
			if (length > 0)
			{
				size_t put = 0;
				// What a closed or failing standard output does not take is lost, as DOS loses it.
				(void)dos_write_handle(s, 1, dos_view_u8_make(chunk, length), &put);
			}
			if (done)
			{
				break;
			}
		}
		dos_cpu_set_al(c, '$');
		return true;
	}

	case 0x0a:
	{
		// Buffered input: gather a line, one key per call, so the machine
		// keeps running while the user types. The count typed so far lives in
		// the buffer's second byte, which on entry to a fresh read is only the
		// template DOS offers for editing, so a new read starts it at zero.
		const uint16_t buffer = dos_cpu_dx(c);
		const uint32_t where = ((uint32_t)dos_cpu_ds(c) << 16) | buffer;
		const uint8_t capacity = dos_read8(s, dos_cpu_ds(c), buffer);
		if (capacity == 0)
		{
			d->line_input = false;
			return true;
		}
		if (!d->line_input || d->line_buffer != where)
		{
			d->line_input = true;
			d->line_buffer = where;
			dos_write8(s, dos_cpu_ds(c), (uint16_t)(buffer + 1), 0);
		}
		uint8_t length = dos_read8(s, dos_cpu_ds(c), (uint16_t)(buffer + 1));
		uint16_t key = 0;
		if (!console_read(s, &key, true))
		{
			return true;
		}

		const uint8_t ch = (uint8_t)(key & 0xff);
		const bool typed = keyboard_input(s);
		if (!typed && ch == 10)
		{
			// The line feed after a carriage return in a redirected file.
			dos_bios_retry_interrupt(s);
			return true;
		}
		// Redirected input also ends a line at the end of the file or when the
		// buffer is full, where the keyboard would wait or beep.
		if (ch == 13 || (!typed && (ch == 0x1a || length + 1 >= capacity)))
		{
			// Only the carriage return is echoed, as DOS does: the cursor
			// goes back to the start of the line and the caller moves on.
			dos_write8(s, dos_cpu_ds(c), (uint16_t)(buffer + 2 + length), 13);
			dos_write8(s, dos_cpu_ds(c), (uint16_t)(buffer + 1), length);
			console_write(s, '\r');
			d->line_input = false;
			return true;
		}
		if (ch == 8)
		{
			if (length > 0)
			{
				--length;
				console_write(s, 8);
				console_write(s, ' ');
				console_write(s, 8);
			}
		}
		else if (ch != 0 && length + 1 < capacity)
		{
			dos_write8(s, dos_cpu_ds(c), (uint16_t)(buffer + 2 + length), ch);
			++length;
			console_write(s, ch);
		}
		dos_write8(s, dos_cpu_ds(c), (uint16_t)(buffer + 1), length);
		dos_bios_retry_interrupt(s);
		return true;
	}

	case 0x0b:
	{
		// A program polling for Ctrl+C, or emptying the keyboard with
		// while (kbhit()) getch(), stops at the end of a redirected file.
		const uint8_t file = dos_handle_file(s, 0);
		dos_cpu_set_al(c, (uint8_t)(file != DOS_NO_FILE && input_ready(s, file) ? 0xff : 0x00));
		return true;
	}

	case 0x0c:
		// Flush the buffer, then run the requested input function.
		{
			uint16_t key = 0;
			while (dos_bios_pop_key(s, &key))
			{
			}
			d->extended_pending = false;
			if (dos_cpu_al(c) == 0x01 || dos_cpu_al(c) == 0x06 || dos_cpu_al(c) == 0x07 || dos_cpu_al(c) == 0x08 ||
			    dos_cpu_al(c) == 0x0a)
			{
				dos_cpu_set_ah(c, dos_cpu_al(c));
				return dos_interrupt(s, 0x21);
			}
			dos_cpu_set_al(c, 0);
			return true;
		}

	case 0x0d: return true;

	case 0x0e:
		d->current_drive = (uint8_t)(dos_cpu_dl(c) < 3 ? dos_cpu_dl(c) : 2);
		dos_cpu_set_al(c, 3); // three drives
		return true;

	case 0x19: dos_cpu_set_al(c, d->current_drive); return true;

	case 0x1a: d->dta = ((uint32_t)dos_cpu_ds(c) << 16) | dos_cpu_dx(c); return true;

	case 0x1b:
	case 0x1c:
		dos_cpu_set_al(c, 0xff);
		dos_cpu_set_cx(c, 512);
		dos_cpu_set_dx(c, 0x1000);
		dos_cpu_set_ds(c, DOS_CALLBACK_SEGMENT);
		dos_cpu_set_bx(c, 0);
		return true;

	case 0x25:
		dos_mem_write16(s, (uint32_t)dos_cpu_al(c) * 4, dos_cpu_dx(c));
		dos_mem_write16(s, (uint32_t)dos_cpu_al(c) * 4 + 2, dos_cpu_ds(c));
		return true;

	case 0x29: parse_fcb_name(s); return true;

	case 0x2a:
	case 0x2c:
	{
		dos_wall_time now = {1990, 1, 1, 1, 0, 0, 0, 0};
		if (dos_host_present(&s->host))
		{
			s->host.clock(s->host.ctx, &now);
		}
		if (dos_cpu_ah(c) == 0x2a)
		{
			dos_cpu_set_cx(c, (uint16_t)now.year);
			dos_cpu_set_dh(c, (uint8_t)now.month);
			dos_cpu_set_dl(c, (uint8_t)now.day);
			dos_cpu_set_al(c, (uint8_t)now.weekday);
		}
		else
		{
			dos_cpu_set_ch(c, (uint8_t)now.hour);
			dos_cpu_set_cl(c, (uint8_t)now.minute);
			dos_cpu_set_dh(c, (uint8_t)now.second);
			dos_cpu_set_dl(c, (uint8_t)now.hundredths);
		}
		return true;
	}

	case 0x2b:
	case 0x2d: dos_cpu_set_al(c, 0); return true;

	case 0x2e: d->verify = dos_cpu_al(c); return true;

	case 0x2f:
		dos_cpu_set_es(c, (uint16_t)(d->dta >> 16));
		dos_cpu_set_bx(c, (uint16_t)d->dta);
		return true;

	case 0x30:
		dos_cpu_set_al(c, d->config.version_major);
		dos_cpu_set_ah(c, d->config.version_minor);
		dos_cpu_set_bx(c, 0);
		dos_cpu_set_cx(c, 0);
		return true;

	case 0x31:
	{
		// Stay resident: keep DX paragraphs of the program's block, its other
		// blocks and its open files.
		uint16_t largest = 0;
		dos_resize(s, d->psp_segment, (uint16_t)(dos_cpu_dx(c) < 6 ? 6 : dos_cpu_dx(c)), &largest);
		terminate(s, dos_cpu_al(c), 3);
		return true;
	}

	case 0x33:
		if (dos_cpu_al(c) == 0)
		{
			dos_cpu_set_dl(c, (uint8_t)(d->ctrl_break ? 1 : 0));
		}
		else if (dos_cpu_al(c) == 1)
		{
			d->ctrl_break = dos_cpu_dl(c) != 0;
		}
		else if (dos_cpu_al(c) == 5)
		{
			dos_cpu_set_dl(c, 3); // boot drive C:
		}
		return true;

	case 0x34:
		dos_cpu_set_es(c, DOS_CALLBACK_SEGMENT);
		dos_cpu_set_bx(c, 0x0100); // InDOS flag, always zero
		return true;

	case 0x35:
		dos_cpu_set_bx(c, dos_mem_read16(s, (uint32_t)dos_cpu_al(c) * 4));
		dos_cpu_set_es(c, dos_mem_read16(s, (uint32_t)dos_cpu_al(c) * 4 + 2));
		return true;

	case 0x36:
	{
		const uint32_t space = dos_host_present(&s->host) ? s->host.free_space(s->host.ctx) : 0x1000000;
		const uint32_t clusters = space / (512 * 8);
		dos_cpu_set_ax(c, 8);   // sectors per cluster
		dos_cpu_set_cx(c, 512); // bytes per sector
		dos_cpu_set_bx(c, (uint16_t)(clusters > 0xfff0 ? 0xfff0 : clusters));
		dos_cpu_set_dx(c, 0xfff0);
		return true;
	}

	case 0x37:
		if (dos_cpu_al(c) == 0)
		{
			dos_cpu_set_dl(c, d->switch_char);
		}
		else if (dos_cpu_al(c) == 1)
		{
			d->switch_char = dos_cpu_dl(c);
		}
		return true;

	case 0x38:
		// Country information: US defaults.
		for (uint16_t i = 0; i < 34; ++i)
		{
			dos_write8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + i), 0);
		}
		dos_write8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + 7), '$');
		dos_write8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + 9), ',');
		dos_write8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + 11), '.');
		dos_write8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + 13), '-');
		dos_write8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + 15), ':');
		dos_cpu_set_bx(c, 1);
		succeed(s);
		return true;

	case 0x39:
	case 0x3a:
	case 0x3b:
	{
		char path[192] = {0};
		const dd_string name = read_dos_path(s, dos_cpu_ds(c), dos_cpu_dx(c), false, dd_slice_of(path, sizeof path));
		if (name.len == 0 || !dos_host_present(&s->host))
		{
			fail(s, error_path_not_found);
			return true;
		}
		bool ok = false;
		if (dos_cpu_ah(c) == 0x39)
		{
			ok = s->host.make_directory(s->host.ctx, name) == DD_OK;
		}
		else if (dos_cpu_ah(c) == 0x3a)
		{
			ok = s->host.remove_directory(s->host.ctx, name) == DD_OK;
		}
		else if (s->host.directory_exists(s->host.ctx, name))
		{
			const size_t drive = name.p[0] >= 'A' && name.p[0] <= 'C' ? (size_t)(name.p[0] - 'A') : 2;
			// DOS keeps no more of a current directory than its 64 bytes.
			set_text(dd_slice_of(d->cwd[drive], sizeof d->cwd[drive]), dos_string_sub(name, 2, name.len - 2));
			ok = true;
		}
		if (!ok)
		{
			fail(s, error_path_not_found);
			return true;
		}
		succeed(s);
		return true;
	}

	case 0x3c:
	case 0x3d:
	case 0x3e:
	case 0x3f:
	case 0x40:
	case 0x41:
	case 0x42:
	case 0x43:
	case 0x45:
	case 0x46:
	case 0x47:
	case 0x4e:
	case 0x4f:
	case 0x56:
	case 0x57:
	case 0x5b: file_functions(s); return true;

	case 0x44: // IOCTL
		switch (dos_cpu_al(c))
		{
		case 0x00: // device information
		{
			const uint8_t file = dos_handle_file(s, dos_cpu_bx(c));
			if (file == DOS_NO_FILE)
			{
				fail(s, error_invalid_handle);
				return true;
			}
			uint16_t info = 0x0002; // a file on drive C:
			switch (d->files[file].device)
			{
			case DOS_DEVICE_CON:
				// The console, unless the host's own stream behind a standard
				// handle is a file, which a C runtime treats differently.
				if (dos_cpu_bx(c) > 2 || !dos_host_present(&s->host) ||
				    dos_host_console_is_device(&s->host, dos_cpu_bx(c)))
				{
					info = 0x80d3;
				}
				break;
			case DOS_DEVICE_NUL: info = 0x8084; break;
			case DOS_DEVICE_AUX: info = 0x80c0; break;
			case DOS_DEVICE_PRN: info = 0xa0c0; break;
			default: break;
			}
			dos_cpu_set_dx(c, info);
			dos_cpu_set_ax(c, info);
			succeed(s);
			return true;
		}
		case 0x01: // set device information
		case 0x0b: // sharing retry count
			succeed(s);
			return true;
		case 0x06: // input status
		case 0x07: // output status
		{
			const uint8_t file = dos_handle_file(s, dos_cpu_bx(c));
			if (file == DOS_NO_FILE)
			{
				fail(s, error_invalid_handle);
				return true;
			}
			dos_cpu_set_al(c, (uint8_t)(dos_cpu_al(c) == 0x07 || input_ready(s, file) ? 0xff : 0x00));
			succeed(s);
			return true;
		}
		case 0x08:                // removable media
			dos_cpu_set_ax(c, 1); // fixed disk
			succeed(s);
			return true;
		case 0x09: // drive is remote
		case 0x0a: // handle is remote
			dos_cpu_set_dx(c, 0);
			succeed(s);
			return true;
		default: fail(s, error_invalid_function); return true;
		}

	case 0x48:
	{
		uint16_t largest = 0;
		const uint16_t block = dos_alloc(s, dos_cpu_bx(c), &largest);
		if (block == 0)
		{
			dos_cpu_set_bx(c, largest);
			fail(s, error_out_of_memory);
			return true;
		}
		dos_cpu_set_ax(c, block);
		succeed(s);
		return true;
	}

	case 0x49:
		if (!dos_free(s, dos_cpu_es(c)))
		{
			fail(s, error_invalid_function);
			return true;
		}
		succeed(s);
		return true;

	case 0x4a:
	{
		uint16_t largest = 0;
		if (!dos_resize(s, dos_cpu_es(c), dos_cpu_bx(c), &largest))
		{
			dos_cpu_set_bx(c, largest);
			fail(s, error_out_of_memory);
			return true;
		}
		succeed(s);
		return true;
	}

	case 0x4b:
		// On success the CPU is at the child's entry point, and the IRET frame
		// was unwound into the saved parent state; a failure, or a command
		// carried out without a child, returns through the frame as usual.
		exec(s);
		return true;

	case 0x4c: terminate(s, dos_cpu_al(c), 0); return true;

	case 0x4d:
		dos_cpu_set_al(c, d->return_code);
		dos_cpu_set_ah(c, d->return_type);
		return true;

	case 0x50: d->psp_segment = dos_cpu_bx(c); return true;

	case 0x51:
	case 0x62: dos_cpu_set_bx(c, d->psp_segment); return true;

	case 0x52:
		// List of lists: point at a zeroed area so a program that walks it
		// finds nothing rather than garbage.
		dos_cpu_set_es(c, DOS_CALLBACK_SEGMENT);
		dos_cpu_set_bx(c, 0x0200);
		return true;

	case 0x54: dos_cpu_set_al(c, d->verify); return true;

	case 0x58:
		if (dos_cpu_al(c) == 0)
		{
			dos_cpu_set_ax(c, 0);
		}
		succeed(s);
		return true;

	case 0x59:
		dos_cpu_set_ax(c, 0);
		dos_cpu_set_bh(c, 0);
		dos_cpu_set_bl(c, 0);
		dos_cpu_set_ch(c, 0);
		return true;

	case 0x5a:
	{
		// Create a temporary file: append a name nothing else has to the path
		// the caller gave, and hand the whole path back.
		char raw[160] = {0};
		const size_t length = dos_read_string(s, dos_cpu_ds(c), dos_cpu_dx(c), dd_slice_of(raw, sizeof raw), 0).len;
		uint16_t handle = 0;
		if (!allocate_handle(s, &handle))
		{
			fail(s, error_too_many_files);
			return true;
		}
		for (uint32_t attempt = 0; attempt < 100 && dos_host_present(&s->host); ++attempt)
		{
			char path[192] = {0};
			snprintf(raw + length, sizeof raw - length, "DOS%05" PRIu32 ".TMP",
			         (uint32_t)((s->cycles + attempt) % 100000));
			const dd_string named = stored_text(dd_view_of(raw, sizeof raw));
			const dd_string resolved = dos_resolve_path(s, named, dd_slice_of(path, sizeof path));
			dos_file_info info = {0};
			if (s->host.file_info(s->host.ctx, resolved, &info) == DD_OK)
			{
				continue;
			}
			const uint8_t attributes = (uint8_t)(dos_cpu_cx(c) & 0x27);
			uint8_t file = DOS_NO_FILE;
			if (dos_open_file(s, resolved, DOS_OPEN_READ_WRITE, true, false, attributes, &file) != DD_OK)
			{
				break;
			}
			for (size_t i = 0; i < named.len; ++i)
			{
				dos_write8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + i), named.p[i]);
			}
			dos_write8(s, dos_cpu_ds(c), (uint16_t)(dos_cpu_dx(c) + named.len), 0);
			return_new_handle(s, handle, file);
			return true;
		}
		fail(s, error_access_denied);
		return true;
	}

	case 0x63:
		dos_cpu_set_al(c, 0);
		succeed(s);
		return true;

	case 0x65:
		dos_cpu_set_ax(c, 0);
		succeed(s);
		return true;

	case 0x67:
	{
		// Set the handle count: a table bigger than the PSP's twenty moves to
		// a block of its own, which the process owns.
		uint16_t size = 0;
		const uint32_t table = handle_table(s, d->psp_segment, &size);
		const uint16_t wanted = dos_cpu_bx(c);
		if (wanted <= size)
		{
			succeed(s);
			return true;
		}
		if (wanted > 255)
		{
			fail(s, error_too_many_files);
			return true;
		}
		uint16_t largest = 0;
		const uint16_t block = dos_alloc(s, (uint16_t)((wanted + 15) / 16), &largest);
		if (block == 0)
		{
			fail(s, error_out_of_memory);
			return true;
		}
		for (uint16_t i = 0; i < wanted; ++i)
		{
			dos_write8(s, block, i, i < size ? dos_mem_read8(s, table + i) : (uint8_t)DOS_NO_FILE);
		}
		dos_write16(s, d->psp_segment, 0x32, wanted);
		dos_write16(s, d->psp_segment, 0x34, 0);
		dos_write16(s, d->psp_segment, 0x36, block);
		succeed(s);
		return true;
	}

	case 0x68:
	case 0x6a: succeed(s); return true;

	default: fail(s, error_invalid_function); return true;
	}
}
