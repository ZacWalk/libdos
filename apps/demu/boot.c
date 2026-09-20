/* libdos by Zac Walker
 *
 * demu --boot: the machine in boot mode, headless. Disk images become drives, the power goes on, and a script of steps
 * runs against the console - wait for some text, type some keys, reboot - as a person at the keyboard would, so a DOS
 * can be tested booting and working from its own disks. */

#include "demu.h"

#include "libdos/debug.h"

#include "libdesktop/base/check.h"
#include "libdesktop/sys/file.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* An IBM PC 5150's clock. */
	IBM_PC_HZ = 4772727,
	/* The sectors one table of a snapshot covers. */
	RUN_SECTORS = 4096,
	/* The BIOS keyboard buffer's head and tail words, in the BIOS data area. */
	BDA_KEYBOARD_HEAD = 0x41a,
	/* The console's first room, doubled as it fills. */
	CONSOLE_START = 65536,
	/* The emulated seconds an --expect waits unless --timeout says otherwise. */
	DEFAULT_TIMEOUT = 120
};

/* A snapshot's copies of the sectors in one run of RUN_SECTORS of them: null for one never written. */
typedef struct sector_run
{
	uint8_t* sectors[RUN_SECTORS];
} sector_run;

/* A disk image file as a drive, through sys. With snapshot what is written stays in memory, and the file is left as it
   was: a sector's copy is found through the table of its run, made when the run is first written to, in arena. */
typedef struct image_drive
{
	sys_file file;
	uint64_t sectors;
	bool open;
	bool snapshot;
	dd_arena* arena;
	sector_run** runs;
	size_t run_count;
} image_drive;

/* A key as the BIOS buffer holds it: the scancode, and the character, 0 for a key that has none. */
typedef struct keystroke
{
	uint8_t scancode;
	uint8_t ascii;
} keystroke;

typedef enum step_kind
{
	STEP_EXPECT,
	STEP_TYPE,
	STEP_REBOOT
} step_kind;

/* A step: the text an expect waits for, the keys a type step types - a run of the keystrokes - and how long it
   waits. */
typedef struct boot_step
{
	const char* text;
	size_t first_key;
	size_t key_count;
	double timeout;
	step_kind kind;
} boot_step;

/* A drive the command line names, by its BIOS number. */
typedef struct drive_option
{
	const char* path;
	uint8_t number;
} drive_option;

/* What the boot's table entries share - everything the console wrote, which the steps search, and whether the trace is
   shown - and the screen's text, too large for a frame. The folder host is the table's ctx, and reaches this through
   its owner. */
typedef struct boot_state
{
	const dd_allocator* alloc;
	uint8_t* console;
	size_t console_length;
	size_t console_capacity;
	bool console_full; /* the allocator refused more room: what the console writes now is lost */
	bool tracing;
	uint8_t screen[DEMU_SCREEN_SIZE];
} boot_state;

static boot_state boot;

static bool is(const char* text, const char* literal)
{
	return strcmp(text, literal) == 0;
}

static void complain(const char* text)
{
	demu_write(SYS_STREAM_ERR, dd_string_cstr(text));
}

/* ---- The drives --------------------------------------------------------------------------------------------- */

static uint8_t* snapshot_copy(const image_drive* d, uint64_t lba)
{
	const uint64_t run = lba / RUN_SECTORS;
	return run < d->run_count && d->runs[run] != NULL ? d->runs[run]->sectors[lba % RUN_SECTORS] : NULL;
}

static uint64_t image_size(void* ctx)
{
	return ((const image_drive*)ctx)->sectors * DOS_SECTOR_SIZE;
}

static dd_status image_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	const image_drive* d = (const image_drive*)ctx;
	size_t done = 0;
	while (done < out.len)
	{
		const uint64_t at = offset + done;
		const size_t within = (size_t)(at % DOS_SECTOR_SIZE);
		const size_t left = out.len - done;
		const size_t take = DOS_SECTOR_SIZE - within < left ? DOS_SECTOR_SIZE - within : left;
		const uint8_t* copy = d->snapshot ? snapshot_copy(d, at / DOS_SECTOR_SIZE) : NULL;
		if (copy != NULL)
		{
			memcpy(out.p + done, copy + within, take);
			done += take;
			continue;
		}
		size_t read = 0;
		if (sys_file_read_at(&d->file, at, dd_slice_u8_make(out.p + done, take), &read, NULL) != DD_OK)
		{
			*got = done;
			return DD_IO;
		}
		done += read;
		if (read < take)
		{
			break;
		}
	}
	*got = done;
	return DD_OK;
}

/* The copy a snapshot keeps of a sector, made from the image's own sector when the sector is first written: null when
   there is no memory for it. */
static uint8_t* snapshot_sector(image_drive* d, uint64_t lba)
{
	const uint64_t run = lba / RUN_SECTORS;
	if (run >= d->run_count)
	{
		return NULL;
	}
	if (d->runs[run] == NULL)
	{
		d->runs[run] = (sector_run*)dd_arena_alloc(d->arena, sizeof(sector_run), _Alignof(sector_run));
		if (d->runs[run] == NULL)
		{
			return NULL;
		}
	}
	uint8_t** slot = &d->runs[run]->sectors[lba % RUN_SECTORS];
	if (*slot == NULL)
	{
		uint8_t* copy = (uint8_t*)dd_arena_alloc(d->arena, DOS_SECTOR_SIZE, 8);
		size_t read = 0;
		if (copy == NULL || sys_file_read_at(&d->file, lba * DOS_SECTOR_SIZE, dd_slice_u8_make(copy, DOS_SECTOR_SIZE),
		                                     &read, NULL) != DD_OK)
		{
			return NULL;
		}
		*slot = copy;
	}
	return *slot;
}

static dd_status image_write_at(void* ctx, uint64_t offset, dd_view_u8 data)
{
	image_drive* d = (image_drive*)ctx;
	if (!d->snapshot)
	{
		size_t done = 0;
		return sys_file_write_at(&d->file, offset, data, &done, NULL) == DD_OK && done == data.len ? DD_OK : DD_IO;
	}
	size_t done = 0;
	while (done < data.len)
	{
		const uint64_t at = offset + done;
		const size_t within = (size_t)(at % DOS_SECTOR_SIZE);
		const size_t left = data.len - done;
		const size_t take = DOS_SECTOR_SIZE - within < left ? DOS_SECTOR_SIZE - within : left;
		uint8_t* copy = snapshot_sector(d, at / DOS_SECTOR_SIZE);
		if (copy == NULL)
		{
			return DD_NO_MEMORY;
		}
		memcpy(copy + within, data.p + done, take);
		done += take;
	}
	return DD_OK;
}

/* Opens a disk image as a drive, its snapshot's tables in arena: false when it cannot be opened or holds no sector. */
static bool image_open(image_drive* d, const char* path, bool snapshot, dd_arena* arena)
{
	memset(d, 0, sizeof *d);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = (uint32_t)(snapshot ? SYS_ACCESS_READ : SYS_ACCESS_READ | SYS_ACCESS_WRITE);
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	uint64_t bytes = 0;
	d->open = sys_file_open(dd_string_cstr(path), mode, &d->file, NULL) == DD_OK;
	if (!d->open || sys_file_size(&d->file, &bytes, NULL) != DD_OK)
	{
		return false;
	}
	d->sectors = bytes / DOS_SECTOR_SIZE;
	d->snapshot = snapshot;
	d->arena = arena;
	if (snapshot && d->sectors != 0)
	{
		d->run_count = (size_t)((d->sectors + RUN_SECTORS - 1) / RUN_SECTORS);
		d->runs = (sector_run**)dd_arena_array(arena, d->run_count, sizeof(sector_run*), _Alignof(sector_run*));
		if (d->runs == NULL)
		{
			return false;
		}
	}
	return d->sectors > 0;
}

static void image_close(image_drive* d)
{
	if (d->open)
	{
		sys_file_close(&d->file);
		d->open = false;
	}
}

/* The drive as a machine is given it: its ctx is the image drive, which must outlive the machine. */
static dos_drive image_table(image_drive* d)
{
	dos_drive drive;
	memset(&drive, 0, sizeof drive);
	drive.reader.size = image_size;
	drive.reader.read_at = image_read_at;
	drive.reader.ctx = d;
	drive.writer.write_at = image_write_at;
	drive.writer.ctx = d;
	return drive;
}

static bool floppy_geometry(uint64_t sectors, dos_drive_geometry* g)
{
	static const struct
	{
		uint64_t sectors;
		dos_drive_geometry geometry;
	} formats[] = {
		{320, {40, 1, 8}},  {360, {40, 1, 9}},   {640, {40, 2, 8}},   {720, {40, 2, 9}},
		{1440, {80, 2, 9}}, {2400, {80, 2, 15}}, {2880, {80, 2, 18}}, {5760, {80, 2, 36}},
	};
	for (size_t i = 0; i < sizeof formats / sizeof formats[0]; ++i)
	{
		if (formats[i].sectors == sectors)
		{
			*g = formats[i].geometry;
			return true;
		}
	}
	return false;
}

/* The heads and sectors a track a partition table says, in *heads and *sectors: every partition in use ends on a
   cylinder, so its last head and sector are the disk's. Zero for both when the entries in use do not agree, or none is,
   or one is not marked active or inactive. */
static void table_geometry(dd_view_u8 sector, uint32_t* heads, uint32_t* sectors)
{
	dd_reader r = dd_reader_make(sector);
	dd_read_seek(&r, 0x1be);
	uint32_t found_heads = 0;
	uint32_t found_sectors = 0;
	bool table = true;
	for (size_t i = 0; i < 4; ++i)
	{
		const uint8_t active = dd_read_u8(&r);
		dd_read_skip(&r, 3); /* the first sector's CHS address */
		const uint8_t type = dd_read_u8(&r);
		const uint8_t last_head = dd_read_u8(&r);
		const uint8_t last_sector = dd_read_u8(&r);
		dd_read_skip(&r, 9); /* the last cylinder, the start and the size */
		if (!table || type == 0)
		{
			continue;
		}
		const uint32_t h = last_head + 1u;
		const uint32_t s = last_sector & 0x3fu;
		table = (active == 0x00 || active == 0x80) && s != 0 &&
		        (found_heads == 0 || (h == found_heads && s == found_sectors));
		found_heads = h;
		found_sectors = s;
	}
	const bool read = !r.failed && table;
	*heads = read ? found_heads : 0;
	*sectors = read ? found_sectors : 0;
}

/* The heads and sectors a track a volume's boot sector says, in *heads and *sectors: zero for both when the sector does
   not start with the jump over a parameter block of 512-byte sectors. */
static void boot_sector_geometry(dd_view_u8 sector, uint32_t* heads, uint32_t* sectors)
{
	dd_reader r = dd_reader_make(sector);
	const uint8_t jump = dd_read_u8(&r);
	dd_read_seek(&r, 11);
	const uint16_t bytes_per_sector = dd_read_u16le(&r);
	dd_read_seek(&r, 24);
	const uint16_t sectors_per_track = dd_read_u16le(&r);
	const uint16_t head_count = dd_read_u16le(&r);
	const bool read = !r.failed && (jump == 0xeb || jump == 0xe9) && bytes_per_sector == 512;
	*heads = read ? head_count : 0;
	*sectors = read ? sectors_per_track : 0;
}

/* The geometry a hard disk was partitioned with. FDISK and dimg end every partition on a cylinder, so each one's last
   head and sector are the disk's heads and sectors per track; a volume with no partition table says in its boot sector.
   Anything else - a blank disk - gets dimg's choice for its size: 63 sectors a track, 16 heads up to 504 MB, 255
   above. */
static dos_drive_geometry hard_disk_geometry(image_drive* d, uint32_t heads, uint32_t sectors_per_track)
{
	uint32_t found_heads = 0;
	uint32_t found_sectors = 0;
	uint8_t first[DOS_SECTOR_SIZE];
	const dd_slice_u8 read = dd_slice_u8_make(first, sizeof first);
	size_t got = 0;
	if (image_read_at(d, 0, read, &got) == DD_OK && got == sizeof first)
	{
		const dd_view_u8 sector = dd_slice_u8_view(read);
		dd_reader r = dd_reader_make(sector);
		dd_read_seek(&r, 510);
		const uint16_t signature = dd_read_u16le(&r);
		if (!r.failed && signature == 0xaa55)
		{
			table_geometry(sector, &found_heads, &found_sectors);
			if (found_heads == 0)
			{
				boot_sector_geometry(sector, &found_heads, &found_sectors);
			}
			if (found_heads == 0 || found_heads > 256 || found_sectors == 0 || found_sectors > 63)
			{
				found_heads = 0;
				found_sectors = 0;
			}
		}
	}
	dos_drive_geometry g;
	g.heads = heads != 0 ? heads : (found_heads != 0 ? found_heads : (d->sectors <= 1024u * 16 * 63 ? 16u : 255u));
	g.sectors_per_track = sectors_per_track != 0 ? sectors_per_track : (found_heads != 0 ? found_sectors : 63u);
	/* However many sectors the image has, the count of cylinders is one the BIOS takes. */
	const uint64_t cylinders = d->sectors / ((uint64_t)g.heads * g.sectors_per_track);
	g.cylinders = cylinders == 0 ? 1 : (cylinders > UINT32_MAX ? UINT32_MAX : (uint32_t)cylinders);
	return g;
}

/* ---- The console -------------------------------------------------------------------------------------------- */

static boot_state* boot_of(void* ctx)
{
	return (boot_state*)dos_folder_host_owner((const dos_folder_host*)ctx);
}

/* Keeps everything the console wrote, which the steps search: one buffer, doubled as it fills. */
static void boot_video_text(void* ctx, uint8_t character)
{
	boot_state* b = boot_of(ctx);
	if (b->console_length == b->console_capacity)
	{
		const size_t capacity = b->console_capacity != 0 ? b->console_capacity * 2 : CONSOLE_START;
		uint8_t* grown = b->console_full ? NULL : (uint8_t*)dd_alloc(b->alloc, capacity);
		if (grown == NULL)
		{
			b->console_full = true;
			return;
		}
		if (b->console_length != 0)
		{
			memcpy(grown, b->console, b->console_length);
		}
		dd_free(b->alloc, b->console, b->console_capacity);
		b->console = grown;
		b->console_capacity = capacity;
	}
	b->console[b->console_length++] = character;
}

static void boot_trace(void* ctx, dd_string text)
{
	if (boot_of(ctx)->tracing)
	{
		char line[DOS_FOLDER_PATH_MAX + 16];
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "%.*s\n", demu_width(text.len), demu_chars(text)));
	}
}

/* The boot's table: the folder host's, with the console and the traces replaced. */
static dos_host boot_table(dos_folder_host* drive)
{
	dos_host table = dos_folder_host_table(drive);
	table.video_text = boot_video_text;
	table.trace = boot_trace;
	return table;
}

/* Where text first is in the console at or after from, in *found: false when it is not there yet. */
static bool console_find(const char* text, size_t from, size_t* found)
{
	const size_t length = strlen(text);
	for (size_t at = from; at + length <= boot.console_length; ++at)
	{
		if (length == 0 || memcmp(boot.console + at, text, length) == 0)
		{
			*found = at;
			return true;
		}
	}
	return false;
}

/* ---- Keys --------------------------------------------------------------------------------------------------- */

/* The keys a US keyboard types a character with: false for one it has no key for. */
static bool keystroke_for(char ch, keystroke* key)
{
	key->ascii = (uint8_t)ch;
	if (ch == ' ')
	{
		key->scancode = 0x39;
		return true;
	}
	static const char* const rows[] = {
		"1234567890-=", "qwertyuiop[]", "asdfghjkl;'`",  "\\zxcvbnm,./",
		"!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"~", "|ZXCVBNM<>?",
	};
	static const uint8_t first[] = {0x02, 0x10, 0x1e, 0x2b};
	for (size_t row = 0; row < sizeof rows / sizeof rows[0] && ch != 0; ++row)
	{
		for (size_t i = 0; rows[row][i] != 0; ++i)
		{
			if (rows[row][i] == ch)
			{
				key->scancode = (uint8_t)(first[row % 4] + i);
				return true;
			}
		}
	}
	return false;
}

static bool starts_with(const char* text, const char* start)
{
	return strncmp(text, start, strlen(start)) == 0;
}

/* --key's names: the keys that are not characters, and Shift, Ctrl or Alt with a key, as an IBM PC's keyboard and
   BIOS give them. */
static bool named_key(const char* name, keystroke* key)
{
	char lower[32];
	const size_t length = strlen(name);
	if (length >= sizeof lower)
	{
		return false;
	}
	for (size_t i = 0; i <= length; ++i)
	{
		lower[i] = (char)(name[i] >= 'A' && name[i] <= 'Z' ? name[i] - 'A' + 'a' : name[i]);
	}

	// clang-format off
	static const struct
	{
		const char* name;
		keystroke key;
	} names[] = {
		{"enter", {0x1c, 0x0d}}, {"esc", {0x01, 0x1b}}, {"tab", {0x0f, 0x09}}, {"backspace", {0x0e, 0x08}},
		{"up", {0x48, 0}}, {"down", {0x50, 0}}, {"left", {0x4b, 0}}, {"right", {0x4d, 0}},
		{"home", {0x47, 0}}, {"end", {0x4f, 0}}, {"pgup", {0x49, 0}}, {"pgdn", {0x51, 0}},
		{"ins", {0x52, 0}}, {"del", {0x53, 0}}, {"shift+tab", {0x0f, 0}},
		{"ctrl+left", {0x73, 0}}, {"ctrl+right", {0x74, 0}}, {"ctrl+home", {0x77, 0}},
		{"ctrl+end", {0x75, 0}}, {"ctrl+pgup", {0x84, 0}}, {"ctrl+pgdn", {0x76, 0}},
	};
	// clang-format on
	for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
	{
		if (is(lower, names[i].name))
		{
			*key = names[i].key;
			return true;
		}
	}

	/* F1-F10, alone or with Shift, Ctrl or Alt: each set of ten has scancodes of its own. */
	static const struct
	{
		const char* prefix;
		uint8_t first;
	} function_keys[] = {{"f", 0x3b}, {"shift+f", 0x54}, {"ctrl+f", 0x5e}, {"alt+f", 0x68}};
	for (size_t i = 0; i < sizeof function_keys / sizeof function_keys[0]; ++i)
	{
		if (!starts_with(lower, function_keys[i].prefix))
		{
			continue;
		}
		const char* number = lower + strlen(function_keys[i].prefix);
		const bool digit = number[0] >= '1' && number[0] <= '9' && number[1] == 0;
		if (!digit && !is(number, "10"))
		{
			continue;
		}
		key->scancode = (uint8_t)(function_keys[i].first + (digit ? number[0] - '1' : 9));
		key->ascii = 0;
		return true;
	}

	/* Ctrl with a letter types its control character - Ctrl+C is ^C - and Alt with a letter types only the key; Alt
	   with a digit has codes of its own. */
	const char last = (char)(length != 0 ? lower[length - 1] : 0);
	const bool letter = last >= 'a' && last <= 'z';
	if (length == 6 && starts_with(lower, "ctrl+") && letter)
	{
		(void)keystroke_for(last, key); /* every letter has a key */
		key->ascii = (uint8_t)(last - 'a' + 1);
		return true;
	}
	if (length == 5 && starts_with(lower, "alt+") && letter)
	{
		(void)keystroke_for(last, key); /* every letter has a key */
		key->ascii = 0;
		return true;
	}
	if (length == 5 && starts_with(lower, "alt+") && last >= '0' && last <= '9')
	{
		key->scancode = (uint8_t)(last == '0' ? 0x81 : 0x78 + (last - '1'));
		key->ascii = 0;
		return true;
	}
	return false;
}

/* Whether the BIOS keyboard buffer is empty: its head is its tail. */
static bool keyboard_empty(const dos_machine* m)
{
	uint8_t words[4];
	if (dos_machine_read_memory(m, BDA_KEYBOARD_HEAD, dd_slice_u8_make(words, sizeof words)) != DD_OK)
	{
		return true;
	}
	return words[0] == words[2] && words[1] == words[3];
}

static void print_screen(const dos_machine* m, sys_stream stream)
{
	size_t length = 0;
	if (dos_machine_text_screen(m, dd_slice_u8_make(boot.screen, sizeof boot.screen), &length) == DD_OK)
	{
		demu_write(stream, dd_string_make(boot.screen, length));
	}
}

/* ---- The command -------------------------------------------------------------------------------------------- */

void demu_boot_usage(void)
{
	demu_write(SYS_STREAM_OUT,
	           dd_string_cstr("Boot mode: an IBM PC with no DOS of its own, booting from disk images\n"
	                          "  demu --boot [drives] [options] [steps]\n\n"
	                          "  -a <image>, -b <image>  floppies in A: and B: (160 KB to 2.88 MB)\n"
	                          "  -c <image>, -d <image>  hard disks C: and D:\n"
	                          "  --from a|c        drive to boot (default A: if it has a floppy, else C:)\n"
	                          "  --chs <h>,<s>     hard disk heads (1-256) and sectors per track (1-63); by\n"
	                          "                    default the partition table's, else 16 heads up to\n"
	                          "                    504 MB and 255 above, with 63 sectors\n"
	                          "  --no-lba          no INT 13h extensions (AH=41h-48h) on the hard disks\n"
	                          "  --mem <KB>        memory fitted, 32 to 640 KB (default 640)\n"
	                          "  --snapshot        keep what is written in memory; the images stay as they were\n"
	                          "  --cpu <model>     8086 (default: an IBM PC's 8088), 8086-strict, 186 or 386\n"
	                          "  --trace           report BIOS calls on stderr\n"
	                          "  --screen          print the screen at the end\n"
	                          "  --log <file>      write all the console's output to a file\n\n"
	                          "Steps, carried out in order:\n"
	                          "  --expect <text>   wait until the console writes <text>, after the last match\n"
	                          "  --type <text>     type <text> as it is\n"
	                          "  --line <text>     type <text> and press Enter\n"
	                          "  --key <name>      press enter, esc, tab, backspace, up, down, left, right,\n"
	                          "                    home, end, pgup, pgdn, ins, del, f1-f10 or shift+tab;\n"
	                          "                    shift+, ctrl+ or alt+ an f-key, ctrl+ or alt+ a letter\n"
	                          "                    (ctrl+c), alt+ a digit, or ctrl+ left, right, home, end,\n"
	                          "                    pgup or pgdn\n"
	                          "  --reboot          power off and on again, keeping the disks\n"
	                          "  --timeout <s>     emulated seconds the --expect steps after it wait (default 120)\n\n"
	                          "Exits 0 when every step has happened, 1 if an --expect timed out and 2 if\n"
	                          "the machine stopped - an instruction an 8088 does not have, say.\n"));
}

/* What the command line asks for: the drives, the steps and the keys they type, and the machine's options. */
typedef struct boot_options
{
	drive_option* drives;
	size_t drive_count;
	boot_step* steps;
	size_t step_count;
	keystroke* keys;
	size_t key_count;
	const char* log_path;
	double timeout;
	uint32_t heads;
	uint32_t sectors_per_track;
	uint32_t memory_kb;
	dos_cpu_model model;
	char from;
	bool lba;
	bool snapshot;
	bool trace;
	bool screen;
} boot_options;

/* The KB of --mem: decimal digits and nothing else - no sign, space or prefix - and no more than UINT32_MAX. */
static bool parse_kb(const char* text, uint32_t* out)
{
	uint64_t value = 0;
	size_t i = 0;
	for (; text[i] >= '0' && text[i] <= '9'; ++i)
	{
		value = value * 10 + (uint64_t)(text[i] - '0');
		if (value > UINT32_MAX)
		{
			return false;
		}
	}
	*out = (uint32_t)value;
	return i != 0 && text[i] == 0;
}

/* Reads one option at args.p[*i] into o: 0, or 2 having said why it will not do. */
static uint8_t parse_option(demu_texts args, size_t* i, boot_options* o)
{
	char line[DEMU_PATH_MAX + 96];
	const char* arg = args.p[*i];
	const bool value = *i + 1 < args.len;
	if ((is(arg, "-a") || is(arg, "-b") || is(arg, "-c") || is(arg, "-d")) && value)
	{
		static const uint8_t numbers[] = {0x00, 0x01, 0x80, 0x81};
		drive_option* drive = &o->drives[o->drive_count++];
		drive->number = numbers[arg[1] - 'a'];
		drive->path = args.p[++*i];
	}
	else if (is(arg, "--from") && value)
	{
		const char* name = args.p[++*i];
		const char letter = (char)(name[0] | 0x20);
		if (name[0] == 0 || name[1] != 0 || (letter != 'a' && letter != 'c'))
		{
			demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "--from wants a or c, not %s\n", name));
			return 2;
		}
		o->from = letter;
	}
	else if (is(arg, "--chs") && value)
	{
		const char* end = NULL;
		const uint64_t heads = demu_strtou(args.p[++*i], &end);
		uint64_t sectors = 0;
		if (*end == ',')
		{
			sectors = demu_strtou(end + 1, &end);
		}
		if (*end != 0 || heads < 1 || heads > 256 || sectors < 1 || sectors > 63)
		{
			complain("--chs wants heads (1-256) and sectors per track (1-63), as 16,63\n");
			return 2;
		}
		o->heads = (uint32_t)heads;
		o->sectors_per_track = (uint32_t)sectors;
	}
	else if (is(arg, "--no-lba"))
	{
		o->lba = false;
	}
	else if (is(arg, "--mem") && value)
	{
		if (!parse_kb(args.p[++*i], &o->memory_kb) || o->memory_kb < 32 || o->memory_kb > 640)
		{
			complain("--mem wants the KB of memory fitted, 32 to 640\n");
			return 2;
		}
	}
	else if (is(arg, "--snapshot"))
	{
		o->snapshot = true;
	}
	else if (is(arg, "--cpu") && value)
	{
		const char* name = args.p[++*i];
		if (is(name, "8086") || is(name, "8088"))
		{
			o->model = DOS_CPU_I8086;
		}
		else if (is(name, "8086-strict"))
		{
			o->model = DOS_CPU_I8086_STRICT;
		}
		else if (is(name, "186"))
		{
			o->model = DOS_CPU_I80186;
		}
		else if (is(name, "386"))
		{
			o->model = DOS_CPU_I386;
		}
		else
		{
			demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "unknown --cpu %s\n", name));
			return 2;
		}
	}
	else if (is(arg, "--trace"))
	{
		o->trace = true;
	}
	else if (is(arg, "--screen"))
	{
		o->screen = true;
	}
	else if (is(arg, "--log") && value)
	{
		o->log_path = args.p[++*i];
	}
	else if (is(arg, "--expect") && value)
	{
		boot_step* step = &o->steps[o->step_count++];
		memset(step, 0, sizeof *step);
		step->kind = STEP_EXPECT;
		step->text = args.p[++*i];
		step->timeout = o->timeout;
	}
	else if ((is(arg, "--type") || is(arg, "--line")) && value)
	{
		const char* text = args.p[++*i];
		boot_step* step = &o->steps[o->step_count++];
		memset(step, 0, sizeof *step);
		step->kind = STEP_TYPE;
		step->first_key = o->key_count;
		for (const char* p = text; *p != 0; ++p)
		{
			if (!keystroke_for(*p, &o->keys[o->key_count++]))
			{
				demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
				           snprintf(line, sizeof line, "%s \"%s\": a character with no key on a US keyboard\n", arg,
				                    text));
				return 2;
			}
		}
		if (is(arg, "--line"))
		{
			o->keys[o->key_count].scancode = 0x1c;
			o->keys[o->key_count++].ascii = 0x0d;
		}
		step->key_count = o->key_count - step->first_key;
	}
	else if (is(arg, "--key") && value)
	{
		const char* name = args.p[++*i];
		boot_step* step = &o->steps[o->step_count++];
		memset(step, 0, sizeof *step);
		step->kind = STEP_TYPE;
		step->first_key = o->key_count;
		if (!named_key(name, &o->keys[o->key_count++]))
		{
			demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "--key %s: not a key name\n", name));
			return 2;
		}
		step->key_count = 1;
	}
	else if (is(arg, "--reboot"))
	{
		boot_step* step = &o->steps[o->step_count++];
		memset(step, 0, sizeof *step);
		step->kind = STEP_REBOOT;
		step->timeout = o->timeout;
	}
	else if (is(arg, "--timeout") && value)
	{
		o->timeout = demu_atof(args.p[++*i]);
	}
	else
	{
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "unknown boot option %s\n\n", arg));
		demu_boot_usage();
		return 2;
	}
	return 0;
}

/* A run of the steps: the keys typed so far and those still to type, and the console as the feed last saw it. */
typedef struct boot_run
{
	dos_machine* m;
	const boot_options* o;
	uint8_t boot_drive;
	size_t key_end; /* the keys the type steps have given so far */
	size_t typed;   /* how many of them have gone into the BIOS buffer */
	size_t seen;    /* the console's length when the feed last looked */
	uint64_t quiet_since;
} boot_run;

static const uint64_t quiet = IBM_PC_HZ / 20;
static const uint64_t slice = IBM_PC_HZ / 100;

/* The cycle seconds of the 5150's time from now end at: none for a time before now, and the end of time for one past
   what the count holds. */
static uint64_t cycles_after(const dos_machine* m, double seconds)
{
	const uint64_t now = dos_machine_cycles(m);
	const double cycles = seconds * IBM_PC_HZ;
	if (!(cycles > 0))
	{
		return now;
	}
	if (cycles >= (double)(UINT64_MAX - now))
	{
		return UINT64_MAX;
	}
	return now + (uint64_t)cycles;
}

/* Typed keys go into the BIOS buffer one at a time, each once the console has been quiet for a moment, as a person
   types: a program that prints a prompt and then flushes the keyboard - FORMAT does - would otherwise throw away a key
   that arrived in between. */
static void feed(boot_run* r)
{
	const uint64_t now = dos_machine_cycles(r->m);
	if (boot.console_length != r->seen)
	{
		r->seen = boot.console_length;
		r->quiet_since = now;
		return;
	}
	if (r->typed >= r->key_end || !keyboard_empty(r->m) || now - r->quiet_since < quiet)
	{
		return;
	}
	const keystroke key = r->o->keys[r->typed++];
	dos_machine_push_key(r->m, key.scancode, key.ascii);
	r->quiet_since = now;
}

/* Runs until the program has read every key typed so far, for up to seconds of emulated time: false if it has not. */
static bool drain(boot_run* r, double seconds)
{
	const uint64_t limit = cycles_after(r->m, seconds);
	while ((r->typed < r->key_end || !keyboard_empty(r->m)) && dos_machine_cycles(r->m) < limit &&
	       !dos_machine_faulted(r->m))
	{
		feed(r);
		(void)dos_machine_exec(r->m, slice);
	}
	return r->typed >= r->key_end && keyboard_empty(r->m);
}

/* The log is written however the run ends: it matters most when it fails. */
static uint8_t finish(const boot_options* o, uint8_t code)
{
	if (o->log_path != NULL && !demu_write_file(o->log_path, dd_view_u8_make(boot.console, boot.console_length)))
	{
		char line[DEMU_PATH_MAX + 32];
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "cannot write %s\n", o->log_path));
		return 2;
	}
	return code;
}

static uint8_t stopped(const boot_run* r)
{
	char line[512];
	dos_debug_registers registers;
	dos_debug_capture_registers(r->m, &registers);
	demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "demu: the machine stopped at %04" PRIX16 ":%04" PRIX16 ": %s\n",
	                    registers.cs, registers.ip, dos_machine_error(r->m)->text));
	print_screen(r->m, SYS_STREAM_ERR);
	return finish(r->o, 2);
}

static uint8_t unread(const boot_run* r)
{
	char line[128];
	const int n = snprintf(line, sizeof line, "demu: %zu typed keys were never read; the screen:\n",
	                       r->key_end - r->typed + (keyboard_empty(r->m) ? 0 : 1));
	demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line), n);
	print_screen(r->m, SYS_STREAM_ERR);
	return finish(r->o, 1);
}

/* Waits for an expect step's text, after the last match: 0, or the exit code when it never came. */
static uint8_t expect(boot_run* r, const boot_step* step, size_t* matched)
{
	char line[DEMU_PATH_MAX + 96];
	const uint64_t limit = cycles_after(r->m, step->timeout);
	const size_t length = strlen(step->text);
	/* What has been searched already is not searched again, but for the end a match could still start in. */
	size_t from = *matched;
	size_t found = 0;
	while (!console_find(step->text, from, &found))
	{
		if (dos_machine_faulted(r->m))
		{
			return stopped(r);
		}
		if (dos_machine_cycles(r->m) >= limit)
		{
			demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "demu: no \"%s\" after %.0f emulated seconds; the screen:\n",
			                    step->text, step->timeout));
			print_screen(r->m, SYS_STREAM_ERR);
			return finish(r->o, 1);
		}
		from = boot.console_length >= length ? boot.console_length - length + 1 : 0;
		from = from > *matched ? from : *matched;
		feed(r);
		(void)dos_machine_exec(r->m, slice);
	}
	/* The text may have come in the slice that stopped the machine. */
	if (dos_machine_faulted(r->m))
	{
		return stopped(r);
	}
	*matched = found + length;
	return 0;
}

/* The steps in order, then the last keys read: the exit code. */
static uint8_t run_steps(boot_run* r)
{
	const boot_options* o = r->o;
	size_t matched = 0;
	for (size_t i = 0; i < o->step_count; ++i)
	{
		const boot_step* step = &o->steps[i];
		switch (step->kind)
		{
		case STEP_TYPE: r->key_end = step->first_key + step->key_count; break;
		case STEP_REBOOT:
		{
			/* What was typed before the restart is read before it. */
			const bool read = drain(r, step->timeout);
			if (dos_machine_faulted(r->m))
			{
				return stopped(r);
			}
			if (!read)
			{
				return unread(r);
			}
			if (dos_machine_power_on(r->m, r->boot_drive, NULL) != DD_OK)
			{
				return stopped(r);
			}
			r->typed = r->key_end;
			r->seen = boot.console_length;
			r->quiet_since = dos_machine_cycles(r->m);
			break;
		}
		case STEP_EXPECT:
		{
			const uint8_t code = expect(r, step, &matched);
			if (code != 0)
			{
				return code;
			}
			break;
		}
		}
	}
	/* Whatever was typed last is read before the machine is left. */
	const bool read = drain(r, o->timeout);
	if (dos_machine_faulted(r->m))
	{
		return stopped(r);
	}
	if (!read)
	{
		return unread(r);
	}
	if (o->screen)
	{
		print_screen(r->m, SYS_STREAM_OUT);
	}
	return finish(o, 0);
}

/* With the machine made: the images attached, the power on, and the steps. */
static uint8_t boot_machine(dos_machine* m, const boot_options* o, image_drive* images, dd_arena* arena)
{
	char line[DEMU_PATH_MAX + 64];
	bool floppy = false;
	for (size_t i = 0; i < o->drive_count; ++i)
	{
		const drive_option* option = &o->drives[i];
		if (!image_open(&images[i], option->path, o->snapshot, arena))
		{
			demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "cannot open the disk image %s\n", option->path));
			return 2;
		}
		const bool hard = (option->number & 0x80) != 0;
		dos_drive_geometry geometry;
		memset(&geometry, 0, sizeof geometry);
		if (hard)
		{
			geometry = hard_disk_geometry(&images[i], o->heads, o->sectors_per_track);
		}
		else if (!floppy_geometry(images[i].sectors, &geometry))
		{
			demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "%s is not the size of a floppy\n", option->path));
			return 2;
		}
		floppy = floppy || !hard;
		const dos_drive table = image_table(&images[i]);
		/* The drive numbers are the BIOS's own, and every geometry here is one INT 13h can describe. */
		const dd_status attached = dos_machine_attach_drive(m, option->number, &table, geometry, o->lba);
		LD_CHECK(attached == DD_OK);
	}
	boot_run run;
	memset(&run, 0, sizeof run);
	run.m = m;
	run.o = o;
	run.boot_drive = (uint8_t)(o->from == 'c' || (o->from == 0 && !floppy) ? 0x80 : 0x00);
	if (dos_machine_power_on(m, run.boot_drive, NULL) != DD_OK)
	{
		return stopped(&run);
	}
	return run_steps(&run);
}

/* With the options read: the drive, the table and the machine, made and given back. */
static uint8_t boot_with(const boot_options* o, dd_arena* arena)
{
	dos_folder_host* drive = demu_folder_create(boot.alloc);
	if (drive == NULL)
	{
		complain("cannot allocate the drive\n");
		return 2;
	}
	dos_folder_host_set_owner(drive, &boot);
	const dos_host table = boot_table(drive);
	dos_machine* m = demu_machine_create(boot.alloc);
	image_drive* images = (image_drive*)dd_arena_array(arena, o->drive_count != 0 ? o->drive_count : 1,
	                                                   sizeof(image_drive), _Alignof(image_drive));
	uint8_t code = 2;
	if (m == NULL || images == NULL)
	{
		complain("cannot allocate the machine\n");
	}
	else
	{
		dos_machine_set_host(m, &table);
		dos_machine_set_cpu_model(m, o->model);
		const dd_status memory = dos_machine_set_memory_kb(m, o->memory_kb);
		LD_CHECK(memory == DD_OK); /* --mem is checked as it is read */
		dos_machine_set_render_enabled(m, false);
		dos_machine_set_cpu_hz(m, IBM_PC_HZ);
		dos_machine_set_trace(m, o->trace);
		code = boot_machine(m, o, images, arena);
	}
	dos_machine_destroy(m, boot.alloc);
	for (size_t i = 0; images != NULL && i < o->drive_count; ++i)
	{
		image_close(&images[i]);
	}
	dos_folder_host_destroy(drive, boot.alloc);
	return code;
}

uint8_t demu_run_boot(demu_texts args, const dd_allocator* alloc)
{
	memset(&boot, 0, sizeof boot);
	boot.alloc = alloc;
	dd_arena arena;
	dd_arena_init_growable(&arena, alloc, 0);

	/* A step or a drive for every argument at the most, and a key for every character of them and one more. */
	size_t characters = 0;
	for (size_t i = 0; i < args.len; ++i)
	{
		characters += strlen(args.p[i]) + 1;
	}
	boot_options o;
	memset(&o, 0, sizeof o);
	const size_t slots = args.len != 0 ? args.len : 1;
	o.drives = (drive_option*)dd_arena_array(&arena, slots, sizeof(drive_option), _Alignof(drive_option));
	o.steps = (boot_step*)dd_arena_array(&arena, slots, sizeof(boot_step), _Alignof(boot_step));
	o.keys = (keystroke*)dd_arena_array(&arena, characters + 1, sizeof(keystroke), _Alignof(keystroke));
	o.timeout = DEFAULT_TIMEOUT;
	o.memory_kb = 640;
	o.model = DOS_CPU_I8086;
	o.lba = true;
	uint8_t code = 0;
	if (o.drives == NULL || o.steps == NULL || o.keys == NULL)
	{
		complain("cannot allocate the machine\n");
		code = 2;
	}
	for (size_t i = 0; code == 0 && i < args.len; ++i)
	{
		code = parse_option(args, &i, &o);
	}
	if (code == 0)
	{
		boot.tracing = o.trace;
		code = boot_with(&o, &arena);
	}
	dd_free(alloc, boot.console, boot.console_capacity);
	boot.console = NULL;
	dd_arena_free(&arena);
	return code;
}
