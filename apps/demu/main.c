/* libdos by Zac Walker
 *
 * demu's entry and its debugger: it describes, disassembles, runs and benchmarks DOS executables headlessly, and hands
 * the program runner, boot mode and the compiler their command lines. The helpers demu.h declares are here as well.
 * The command line is read through sys, as UTF-8 on every system. */

#include "demu.h"

#include "libdos/debug.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* The samples one 60 Hz frame of sound takes. */
	SAMPLES_PER_FRAME = DOS_SAMPLE_RATE / 60,
	/* The bytes of a BMP's headers, and of a WAV's. */
	BMP_HEADER_SIZE = 54,
	WAV_HEADER_SIZE = 44,
	/* The room a DOS path the debugger makes has, as it always had. */
	DOS_PATH_ROOM = 160
};

/* A program's path on its drive, as the debugger makes it: C:\ and its name, NUL-terminated. */
typedef struct drive_path
{
	char text[DOS_PATH_ROOM];
} drive_path;

/* demu's state: the allocator every part takes its memory from, how the host writes paths, and what a command's output
   is made in, too large for a frame. */
typedef struct demu_app
{
	const dd_allocator* alloc;
	bool windows;
	uint8_t screen[DEMU_SCREEN_SIZE];
	uint8_t state[DOS_DEBUG_TEXT_SIZE];
	char directory[DEMU_PATH_MAX];
	char name[DEMU_PATH_MAX];
} demu_app;

static demu_app app;

/* ---- The helpers demu.h declares ---------------------------------------------------------------------------- */

demu_texts demu_texts_from(demu_texts texts, size_t first)
{
	demu_texts rest;
	rest.p = first < texts.len ? texts.p + first : NULL;
	rest.len = first < texts.len ? texts.len - first : 0;
	return rest;
}

void demu_write(sys_stream stream, dd_string text)
{
	if (text.len == 0)
	{
		return;
	}
	/* A stream that cannot be written has nowhere to say so. */
	(void)sys_console_write_text(stream, text, NULL);
}

void demu_print(sys_stream stream, dd_view_u8 buffer, int made)
{
	if (made <= 0 || buffer.len == 0)
	{
		return;
	}
	const size_t length = (size_t)made < buffer.len ? (size_t)made : buffer.len - 1;
	demu_write(stream, dd_string_make(buffer.p, length));
}

char demu_upper(char c)
{
	return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

bool demu_same_text(const char* a, const char* b)
{
	for (; *a != 0 && *b != 0; ++a, ++b)
	{
		if (demu_upper(*a) != demu_upper(*b))
		{
			return false;
		}
	}
	return *a == *b;
}

static bool is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static bool is_digit(char c)
{
	return c >= '0' && c <= '9';
}

static uint32_t digit_of(char c)
{
	return (uint32_t)(c - '0');
}

int32_t demu_atoi(const char* text)
{
	const char* p = text;
	while (is_space(*p))
	{
		++p;
	}
	bool negative = false;
	if (*p == '+' || *p == '-')
	{
		negative = *p == '-';
		++p;
	}
	int64_t value = 0;
	for (; is_digit(*p); ++p)
	{
		if (value <= INT32_MAX)
		{
			value = value * 10 + (int64_t)digit_of(*p);
		}
	}
	value = negative ? -value : value;
	return value > INT32_MAX ? INT32_MAX : (value < INT32_MIN ? INT32_MIN : (int32_t)value);
}

uint64_t demu_strtou(const char* text, const char** end)
{
	const char* p = text;
	while (is_space(*p))
	{
		++p;
	}
	bool negative = false;
	if (*p == '+' || *p == '-')
	{
		negative = *p == '-';
		++p;
	}
	if (!is_digit(*p))
	{
		*end = text;
		return 0;
	}
	uint64_t value = 0;
	bool past = false;
	for (; is_digit(*p); ++p)
	{
		const uint64_t digit = digit_of(*p);
		if (value > (UINT64_MAX - digit) / 10)
		{
			past = true;
		}
		else
		{
			value = value * 10 + digit;
		}
	}
	*end = p;
	if (past)
	{
		return UINT64_MAX;
	}
	return negative ? (uint64_t)0 - value : value;
}

double demu_atof(const char* text)
{
	const char* p = text;
	while (is_space(*p))
	{
		++p;
	}
	bool negative = false;
	if (*p == '+' || *p == '-')
	{
		negative = *p == '-';
		++p;
	}
	/* The digits as one number, and the power of ten that places its point. */
	double digits = 0.0;
	int32_t power = 0;
	for (; is_digit(*p); ++p)
	{
		digits = digits * 10.0 + (double)digit_of(*p);
	}
	if (*p == '.')
	{
		for (++p; is_digit(*p); ++p)
		{
			digits = digits * 10.0 + (double)digit_of(*p);
			power = power > -400 ? power - 1 : power;
		}
	}
	if ((*p == 'e' || *p == 'E') && (is_digit(p[1]) || ((p[1] == '+' || p[1] == '-') && is_digit(p[2]))))
	{
		++p;
		bool down = false;
		if (*p == '+' || *p == '-')
		{
			down = *p == '-';
			++p;
		}
		int32_t exponent = 0;
		for (; is_digit(*p); ++p)
		{
			exponent = exponent < 400 ? exponent * 10 + (int32_t)digit_of(*p) : exponent;
		}
		power += down ? -exponent : exponent;
	}
	double scale = 1.0;
	const int32_t steps = power < 0 ? -power : power;
	for (int32_t i = 0; i < steps && i < 800; ++i)
	{
		scale *= 10.0;
	}
	const double value = power < 0 ? digits / scale : digits * scale;
	return negative ? -value : value;
}

bool demu_windows_paths(void)
{
	return app.windows;
}

bool demu_read_file(const char* path, const dd_allocator* alloc, dd_slice_u8* out)
{
	const dd_string name = dd_string_cstr(path);
	/* A file that changes between measuring it and reading it is measured again, a few times. */
	for (int attempt = 0; attempt < 4; ++attempt)
	{
		size_t size = 0;
		const dd_status measured = sys_file_read_all(name, dd_slice_u8_make(NULL, 0), &size, NULL);
		if (measured != DD_TOO_SMALL || size == 0)
		{
			return false;
		}
		uint8_t* bytes = (uint8_t*)dd_alloc(alloc, size);
		if (bytes == NULL)
		{
			return false;
		}
		size_t got = 0;
		const dd_status read = sys_file_read_all(name, dd_slice_u8_make(bytes, size), &got, NULL);
		if (read == DD_OK && got == size)
		{
			*out = dd_slice_u8_make(bytes, size);
			return true;
		}
		dd_free(alloc, bytes, size);
		if (read != DD_TOO_SMALL && read != DD_CHANGED && read != DD_OK)
		{
			return false;
		}
	}
	return false;
}

bool demu_write_file(const char* path, dd_view_u8 bytes)
{
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_ALWAYS;
	mode.share = SYS_SHARE_ALL;
	sys_file file;
	memset(&file, 0, sizeof file);
	if (sys_file_open(dd_string_cstr(path), mode, &file, NULL) != DD_OK)
	{
		return false;
	}
	size_t done = 0;
	const dd_status status = bytes.len != 0 ? sys_file_write_at(&file, 0, bytes, &done, NULL) : DD_OK;
	sys_file_close(&file);
	return status == DD_OK && done == bytes.len;
}

dos_machine* demu_machine_create(const dd_allocator* alloc)
{
	dos_machine_config config;
	memset(&config, 0, sizeof config);
	config.model = DOS_CPU_I386;
	config.version_major = 5;
	config.version_minor = 0;
	config.scratch_size = DEMU_MACHINE_SCRATCH;
	config.alloc = alloc;
	dos_machine* m = NULL;
	return dos_machine_create(&config, alloc, &m) == DD_OK ? m : NULL;
}

dos_folder_host* demu_folder_create(const dd_allocator* alloc)
{
	dos_folder_host_config config;
	memset(&config, 0, sizeof config);
	config.alloc = alloc;
	dos_folder_host* h = NULL;
	return dos_folder_host_create(&config, alloc, &h, NULL) == DD_OK ? h : NULL;
}

/* ---- The debugger ------------------------------------------------------------------------------------------- */

static void say(const char* text)
{
	demu_write(SYS_STREAM_OUT, dd_string_cstr(text));
}

static void no_machine(void)
{
	say("demu: cannot allocate the machine\n");
}

/* What --info shows of an MZ header, read field by field. */
typedef struct info_header
{
	uint32_t bytes_in_last_block;
	uint32_t blocks;
	uint32_t relocations;
	uint32_t header_paragraphs;
	uint32_t min_alloc;
	uint32_t max_alloc;
	uint32_t ss;
	uint32_t sp;
	uint32_t ip;
	uint32_t cs;
	uint32_t relocation_table;
} info_header;

/* The header of an MZ file from the reader past its signature: false when the file is shorter than the two paragraphs
   the smallest header takes. */
static bool read_info_header(dd_reader* r, info_header* h)
{
	h->bytes_in_last_block = dd_read_u16le(r);
	h->blocks = dd_read_u16le(r);
	h->relocations = dd_read_u16le(r);
	h->header_paragraphs = dd_read_u16le(r);
	h->min_alloc = dd_read_u16le(r);
	h->max_alloc = dd_read_u16le(r);
	h->ss = dd_read_u16le(r);
	h->sp = dd_read_u16le(r);
	dd_read_skip(r, 2); /* the checksum */
	h->ip = dd_read_u16le(r);
	h->cs = dd_read_u16le(r);
	h->relocation_table = dd_read_u16le(r);
	dd_read_skip(r, 6); /* the overlay number, and the rest of the second paragraph */
	return !r->failed;
}

/* Whether an MZ file carries a Windows NE image: its header has room for the new header's offset, at 3Ch, and NE is
   where that points. */
static bool has_ne_image(dd_view_u8 data, const info_header* h)
{
	if (h->relocation_table < 0x40)
	{
		return false;
	}
	dd_reader r = dd_reader_make(data);
	dd_read_seek(&r, 0x3c);
	const uint32_t extended = dd_read_u32le(&r);
	dd_read_seek(&r, extended);
	const uint16_t signature = dd_read_u16le(&r);
	return !r.failed && signature == 0x454e; /* NE */
}

uint8_t demu_show_info(const char* path, const dd_allocator* alloc)
{
	char line[DEMU_PATH_MAX + 64];
	dd_slice_u8 file;
	if (!demu_read_file(path, alloc, &file))
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Cannot read %s\n", path));
		return 1;
	}
	const dd_view_u8 data = dd_slice_u8_view(file);
	const size_t size = data.len;
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "%s, %zu bytes\n", path, size));
	dd_reader r = dd_reader_make(data);
	const uint16_t signature = dd_read_u16le(&r);
	const bool mz = !r.failed && signature == 0x5a4d; /* MZ */
	info_header h = {0};
	/* The loader takes any file that starts with MZ for an executable, so one too short to have a header is described
	   as a broken one, not as a COM file it will never be run as. */
	if (mz && !read_info_header(&r, &h))
	{
		say("  format             MZ executable with a truncated header; it will not load\n");
	}
	else if (mz)
	{
		uint32_t image_length = h.blocks * 512;
		if (h.bytes_in_last_block != 0 && image_length >= 512)
		{
			image_length = image_length - 512 + h.bytes_in_last_block;
		}
		const uint32_t header_length = h.header_paragraphs * 16;
		const uint32_t body_length = image_length >= header_length ? image_length - header_length : 0;
		say("  format             MZ executable\n");
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line,
		                    "  image size         %" PRIu32 " bytes (%" PRIu32 " header, %" PRIu32 " body)\n",
		                    image_length, header_length, body_length));
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "  relocations        %" PRIu32 " at %04" PRIX32 "h\n", h.relocations,
		                    h.relocation_table));
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "  extra paragraphs   min %" PRIu32 ", max %" PRIu32 "\n", h.min_alloc,
		                    h.max_alloc));
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "  entry point        CS:IP %04" PRIX32 ":%04" PRIX32 "\n", h.cs, h.ip));
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "  initial stack      SS:SP %04" PRIX32 ":%04" PRIX32 "\n", h.ss, h.sp));
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "  memory needed      %" PRIu32 " KiB\n",
		                    (body_length + h.min_alloc * 16 + 1023) / 1024));
		if (has_ne_image(data, &h))
		{
			say("  note               contains a Windows NE image\n");
		}
	}
	else
	{
		say("  format             COM (loaded at PSP:0100)\n");
	}
	dd_free(alloc, file.p, file.len);
	return 0;
}

/* The folder a program lives in, "." for none, into app.directory, and its name into app.name. */
static void split_path(const char* path)
{
	const char* last = path;
	for (const char* p = path; *p != 0; ++p)
	{
		if (*p == '\\' || *p == '/')
		{
			last = p + 1;
		}
	}
	const size_t length = (size_t)(last - path);
	if (length == 0)
	{
		(void)snprintf(app.directory, sizeof app.directory, ".");
	}
	else
	{
		/* A folder at the root keeps its separator: "/". */
		(void)snprintf(app.directory, sizeof app.directory, "%.*s", demu_width(length > 1 ? length - 1 : 1), path);
	}
	(void)snprintf(app.name, sizeof app.name, "%s", last);
}

/* The machine's reason for stopping, or for not loading, as a line of its own. */
static void say_error(const dos_machine* m, const char* prefix)
{
	char line[512];
	const int n = snprintf(line, sizeof line, "%s%s\n", prefix, dos_machine_error(m)->text);
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line), n);
}

static uint8_t disassemble_file(const char* path, int32_t count)
{
	char line[DEMU_PATH_MAX + 64];
	dd_slice_u8 file;
	if (!demu_read_file(path, app.alloc, &file))
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Cannot read %s\n", path));
		return 1;
	}
	dos_machine* m = demu_machine_create(app.alloc);
	if (m == NULL)
	{
		no_machine();
		dd_free(app.alloc, file.p, file.len);
		return 1;
	}
	split_path(path);
	char dos_path[DOS_PATH_ROOM];
	(void)snprintf(dos_path, sizeof dos_path, "C:\\%.150s", app.name);
	const dd_status loaded = dos_machine_load_program(m, dd_slice_u8_view(file), dd_string_cstr(dos_path),
	                                                  dd_string_cstr(""), NULL);
	dd_free(app.alloc, file.p, file.len);
	if (loaded != DD_OK)
	{
		say_error(m, "");
		dos_machine_destroy(m, app.alloc);
		return 1;
	}
	dos_debug_registers registers;
	dos_debug_capture_registers(m, &registers);
	uint16_t offset = registers.ip;
	for (int32_t i = 0; i < count; ++i)
	{
		const dos_disassembly instruction = dos_disassemble(m, registers.cs, offset);
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "%04" PRIX16 ":%04" PRIX16 "  %-14s %s\n", registers.cs, offset,
		                    instruction.bytes, instruction.text));
		offset = (uint16_t)(offset + instruction.length);
	}
	dos_machine_destroy(m, app.alloc);
	return 0;
}

/* Mounts the folder a program lives in and loads the program, with its path on the drive in dos_path, which is what
   every command that runs one needs. */
static bool mount_and_load(const char* path, dos_folder_host* host, dos_machine* m, const char* command_line,
                           drive_path* dos_path)
{
	char line[DEMU_PATH_MAX + 64];
	dd_slice_u8 file;
	if (!demu_read_file(path, app.alloc, &file))
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Cannot read %s\n", path));
		return false;
	}
	split_path(path);
	if (dos_folder_host_set_root(host, dd_string_cstr(app.directory)) != DD_OK)
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Cannot mount %s\n", app.directory));
		dd_free(app.alloc, file.p, file.len);
		return false;
	}
	const dos_host table = dos_folder_host_table(host);
	dos_machine_set_host(m, &table);
	(void)snprintf(dos_path->text, sizeof dos_path->text, "C:\\%.150s", app.name);
	const dd_status loaded = dos_machine_load_program(m, dd_slice_u8_view(file), dd_string_cstr(dos_path->text),
	                                                  dd_string_cstr(command_line), NULL);
	dd_free(app.alloc, file.p, file.len);
	if (loaded != DD_OK)
	{
		say_error(m, "");
		return false;
	}
	return true;
}

/* A folder host's verbose lines, as the debugger prints them. */
static void print_host_line(void* owner, dd_string text)
{
	(void)owner;
	char line[DOS_FOLDER_PATH_MAX + 64];
	const int n = snprintf(line, sizeof line, "[host] %.*s\n", demu_width(text.len), demu_chars(text));
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line), n);
}

/* Types one character on the emulated keyboard. Going through dos_machine_key rather than the BIOS buffer means a
   program reading raw scancodes sees what it expects. */
static dos_machine_key key_from_char(char c)
{
	static const char* const rows[3] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
	static const dos_machine_key first[3] = {DOS_KEY_Q, DOS_KEY_A, DOS_KEY_Z};
	static const char digits[] = "1234567890";
	const char lower = (char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
	for (size_t row = 0; row < 3; ++row)
	{
		for (size_t i = 0; rows[row][i] != 0; ++i)
		{
			if (rows[row][i] == lower)
			{
				return (dos_machine_key)((size_t)first[row] + i);
			}
		}
	}
	for (size_t i = 0; digits[i] != 0; ++i)
	{
		if (digits[i] == lower)
		{
			return (dos_machine_key)((size_t)DOS_KEY_NUM1 + i);
		}
	}
	switch (lower)
	{
	case ' ': return DOS_KEY_SPACE;
	case '\n':
	case '\r': return DOS_KEY_ENTER;
	case 27: return DOS_KEY_ESCAPE;
	default: return DOS_KEY_NONE;
	}
}

/* Writes the picture as a 24-bit BMP, bottom row first: the one practical way to check a graphics mode from a
   script. */
static bool write_bmp(const char* path, dd_image_view picture)
{
	if (picture.width <= 0 || picture.height <= 0 || picture.pixels == NULL)
	{
		return false;
	}
	const size_t width = (size_t)picture.width;
	const size_t height = (size_t)picture.height;
	const size_t row_bytes = (width * 3 + 3) & ~(size_t)3;
	const size_t image_size = row_bytes * height;
	const size_t file_size = BMP_HEADER_SIZE + image_size;
	uint8_t* bytes = (uint8_t*)dd_alloc(app.alloc, file_size);
	if (bytes == NULL)
	{
		return false;
	}
	memset(bytes, 0, file_size);
	dd_writer w = dd_writer_make(dd_slice_u8_make(bytes, file_size));
	dd_write_u8(&w, 'B');
	dd_write_u8(&w, 'M');
	dd_write_u32le(&w, (uint32_t)file_size);
	dd_write_u32le(&w, 0);
	dd_write_u32le(&w, BMP_HEADER_SIZE);
	dd_write_u32le(&w, 40);
	dd_write_u32le(&w, (uint32_t)picture.width);
	dd_write_u32le(&w, (uint32_t)picture.height);
	dd_write_u16le(&w, 1);
	dd_write_u16le(&w, 24);
	dd_write_u32le(&w, 0);
	dd_write_u32le(&w, (uint32_t)image_size);
	for (size_t y = 0; y < height; ++y)
	{
		const uint8_t* source = picture.pixels + (height - 1 - y) * (size_t)picture.stride;
		uint8_t* row = bytes + BMP_HEADER_SIZE + y * row_bytes;
		for (size_t x = 0; x < width; ++x)
		{
			/* DD_PIXEL_BGRX8: blue, green and red, as a BMP keeps them. */
			row[x * 3 + 0] = source[x * 4 + 0];
			row[x * 3 + 1] = source[x * 4 + 1];
			row[x * 3 + 2] = source[x * 4 + 2];
		}
	}
	const bool written = !w.failed && demu_write_file(path, dd_view_u8_make(bytes, file_size));
	dd_free(app.alloc, bytes, file_size);
	return written;
}

/* The sound a run makes, written to a WAV file a frame at a time: 16-bit mono at DOS_SAMPLE_RATE. */
typedef struct wav_file
{
	sys_file file;
	uint64_t samples;
	int32_t peak;
	bool open;
	bool failed;
} wav_file;

static void wav_open(wav_file* wav, const char* path)
{
	memset(wav, 0, sizeof *wav);
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_WRITE;
	mode.disposition = SYS_CREATE_ALWAYS;
	mode.share = SYS_SHARE_ALL;
	wav->open = sys_file_open(dd_string_cstr(path), mode, &wav->file, NULL) == DD_OK;
	wav->failed = !wav->open;
}

static void wav_add(wav_file* wav, dd_view_i16 samples)
{
	for (size_t i = 0; i < samples.len; ++i)
	{
		const int32_t level = samples.p[i] < 0 ? -(int32_t)samples.p[i] : (int32_t)samples.p[i];
		wav->peak = level > wav->peak ? level : wav->peak;
	}
	if (!wav->failed)
	{
		size_t done = 0;
		const dd_view_u8 bytes = dd_view_of(samples.p, samples.len * sizeof samples.p[0]);
		wav->failed = sys_file_write_at(&wav->file, WAV_HEADER_SIZE + wav->samples * 2, bytes, &done, NULL) != DD_OK ||
		              done != bytes.len;
	}
	wav->samples += samples.len;
}

/* Writes the header, now that the length is known, and closes the file: false when any of it could not be written. */
static bool wav_close(wav_file* wav)
{
	if (wav->open)
	{
		uint8_t header[WAV_HEADER_SIZE];
		const uint64_t data_size = wav->samples * 2;
		dd_writer w = dd_writer_make(dd_slice_u8_make(header, sizeof header));
		dd_write_bytes(&w, dd_string_bytes(dd_string_cstr("RIFF")));
		dd_write_u32le(&w, (uint32_t)(36 + data_size));
		dd_write_bytes(&w, dd_string_bytes(dd_string_cstr("WAVEfmt ")));
		dd_write_u32le(&w, 16);
		dd_write_u16le(&w, 1); /* PCM */
		dd_write_u16le(&w, 1); /* one channel */
		dd_write_u32le(&w, DOS_SAMPLE_RATE);
		dd_write_u32le(&w, DOS_SAMPLE_RATE * 2);
		dd_write_u16le(&w, 2);  /* the bytes of a sample */
		dd_write_u16le(&w, 16); /* its bits */
		dd_write_bytes(&w, dd_string_bytes(dd_string_cstr("data")));
		dd_write_u32le(&w, (uint32_t)data_size);
		size_t done = 0;
		if (!wav->failed)
		{
			wav->failed = sys_file_write_at(&wav->file, 0, dd_writer_written(&w), &done, NULL) != DD_OK ||
			              done != sizeof header;
		}
		sys_file_close(&wav->file);
		wav->open = false;
	}
	return !wav->failed;
}

/* What --run is asked to do. */
typedef struct run_options
{
	const char* path;
	const char* command_line;
	const char* bmp_path;
	const char* wav_path;
	const char* keys;
	int32_t frames;
	int32_t trace_tail;
	int32_t key_delay;
	bool screen;
	bool trace;
	bool state;
} run_options;

/* One instruction of the trace tail: where it was, the registers it found and what it was. */
typedef struct trace_entry
{
	uint16_t cs, ip, ax, bx, cx, dx, si, di;
	char text[64];
} trace_entry;

/* Runs instruction by instruction, keeping the most recent ones, so that a program that fails can be read backwards
   from where it stopped. */
static bool trace_tail(dos_machine* m, const run_options* o)
{
	char line[256];
	const size_t capacity = (size_t)o->trace_tail;
	size_t bytes = 0;
	if (!dd_mul_size(capacity, sizeof(trace_entry), &bytes))
	{
		bytes = SIZE_MAX;
	}
	trace_entry* ring = bytes != SIZE_MAX ? (trace_entry*)dd_alloc(app.alloc, bytes) : NULL;
	if (ring == NULL)
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "No memory to keep %" PRId32 " instructions\n", o->trace_tail));
		return false;
	}
	uint64_t count = 0;
	const uint64_t budget = (uint64_t)o->frames * dos_machine_cycles_per_frame(m);
	uint64_t spent = 0;
	while (spent < budget && !dos_machine_exited(m))
	{
		trace_entry* entry = &ring[count % capacity];
		dos_debug_registers registers;
		dos_debug_capture_registers(m, &registers);
		entry->cs = registers.cs;
		entry->ip = registers.ip;
		entry->ax = registers.ax;
		entry->bx = registers.bx;
		entry->cx = registers.cx;
		entry->dx = registers.dx;
		entry->si = registers.si;
		entry->di = registers.di;
		const dos_disassembly instruction = dos_disassemble(m, entry->cs, entry->ip);
		memcpy(entry->text, instruction.text, sizeof entry->text);
		++count;
		spent += dos_machine_step(m);
	}
	const uint64_t first = count > capacity ? count - capacity : 0;
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "--- last %" PRIu64 " instructions of %" PRIu64 " ---\n", count - first,
	                    count));
	for (uint64_t i = first; i < count; ++i)
	{
		const trace_entry* entry = &ring[i % capacity];
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line,
		                    "%04" PRIX16 ":%04" PRIX16 "  %-26s AX=%04" PRIX16 " BX=%04" PRIX16 " CX=%04" PRIX16
		                    " DX=%04" PRIX16 " SI=%04" PRIX16 " DI=%04" PRIX16 "\n",
		                    entry->cs, entry->ip, entry->text, entry->ax, entry->bx, entry->cx, entry->dx, entry->si,
		                    entry->di));
	}
	dd_free(app.alloc, ring, bytes);
	return true;
}

/* Runs frame by frame, typing --keys as it goes and keeping the sound for --wav. */
static void run_frames(dos_machine* m, const run_options* o)
{
	char line[DEMU_PATH_MAX + 64];
	wav_file wav;
	memset(&wav, 0, sizeof wav);
	if (o->wav_path != NULL)
	{
		dos_machine_set_audio_enabled(m, true);
		wav_open(&wav, o->wav_path);
	}
	size_t typed = 0;
	dos_machine_key held = DOS_KEY_NONE;
	for (int32_t frame = 0; frame < o->frames && !dos_machine_exited(m); ++frame)
	{
		if (held != DOS_KEY_NONE)
		{
			dos_machine_key_up(m, held);
			held = DOS_KEY_NONE;
		}
		else if (o->keys != NULL && o->keys[typed] != 0 && frame % o->key_delay == 0)
		{
			held = key_from_char(o->keys[typed++]);
			if (held != DOS_KEY_NONE)
			{
				dos_machine_key_down(m, held);
			}
		}
		(void)dos_machine_exec(m, dos_machine_cycles_per_frame(m));
		if (o->wav_path != NULL)
		{
			int16_t samples[SAMPLES_PER_FRAME];
			dos_machine_generate_audio(m, (dd_slice_i16){samples, SAMPLES_PER_FRAME});
			wav_add(&wav, (dd_view_i16){samples, SAMPLES_PER_FRAME});
		}
	}
	if (o->wav_path != NULL)
	{
		if (wav_close(&wav))
		{
			demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "Wrote %s (%.1f s, peak %" PRId32 " of 32767)\n", o->wav_path,
			                    (double)wav.samples / DOS_SAMPLE_RATE, wav.peak));
		}
		else
		{
			demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "Cannot write %s\n", o->wav_path));
		}
	}
}

/* Mounts the folder and drops the machine at the shell's prompt, typing --args in for it. */
static bool start_shell(dos_machine* m, dos_folder_host* host, const run_options* o)
{
	char line[DOS_FOLDER_PATH_MAX + 64];
	if (dos_folder_host_set_root(host, dd_string_cstr(o->path)) != DD_OK)
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Cannot mount %s\n", o->path));
		return false;
	}
	const dos_host table = dos_folder_host_table(host);
	dos_machine_set_host(m, &table);
	dos_machine_set_trace(m, o->trace);
	const dd_string root = dos_folder_host_root(host);
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "Mounted %.*s, at the shell prompt\n", demu_width(root.len),
	                    demu_chars(root)));
	dos_machine_start_shell(m);
	for (const char* p = o->command_line; *p != 0;)
	{
		for (int i = 0; i < 8 && *p != 0; ++i)
		{
			dos_machine_push_key(m, 0, (uint8_t)*p++);
		}
		(void)dos_machine_exec(m, dos_machine_cycles_per_frame(m));
	}
	if (o->command_line[0] != 0)
	{
		dos_machine_push_key(m, 0x1c, 13);
	}
	return true;
}

/* What the run left: how it ended, and the state, the screen and the picture asked for. */
static void report_run(dos_machine* m, const run_options* o)
{
	char line[DEMU_PATH_MAX + 64];
	if (dos_machine_exited(m))
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Program exited with code %" PRIu32 "\n",
		                    (uint32_t)dos_machine_exit_code(m)));
	}
	else
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Still running after %" PRId32 " frames\n", o->frames));
	}
	if (dos_machine_error(m)->text[0] != 0)
	{
		say_error(m, "First problem: ");
	}
	if (o->state)
	{
		dos_debug_state state;
		memset(&state, 0, sizeof state);
		dos_debug_capture(m, &state);
		size_t length = 0;
		if (dos_debug_format(&state, dd_slice_u8_make(app.state, sizeof app.state), &length) == DD_OK)
		{
			demu_write(SYS_STREAM_OUT, dd_string_make(app.state, length));
		}
	}
	if (o->screen)
	{
		dos_video_info video;
		dos_machine_video(m, &video);
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "--- video mode %02" PRIX32 "h, %" PRId32 "x%" PRId32 " ---\n",
		                    (uint32_t)video.mode, video.width, video.height));
		size_t length = 0;
		if (dos_machine_text_screen(m, dd_slice_u8_make(app.screen, sizeof app.screen), &length) == DD_OK)
		{
			demu_write(SYS_STREAM_OUT, dd_string_make(app.screen, length));
		}
	}
	if (o->bmp_path != NULL)
	{
		/* Stepped an instruction at a time, the machine drew nothing: it draws its picture now. */
		if (o->trace_tail > 0)
		{
			(void)dos_machine_exec(m, 0);
		}
		if (write_bmp(o->bmp_path, dos_machine_picture(m)))
		{
			demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "Wrote %s (%" PRId32 "x%" PRId32 ")\n", o->bmp_path,
			                    dos_machine_width(m), dos_machine_height(m)));
		}
		else
		{
			demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "Cannot write %s\n", o->bmp_path));
		}
	}
}

static uint8_t run_program(const run_options* o)
{
	char line[DEMU_PATH_MAX + 128];
	sys_file_info info;
	const bool is_directory = sys_path_info(dd_string_cstr(o->path), &info, NULL) == DD_OK &&
	                          info.kind == SYS_KIND_DIRECTORY;
	dos_folder_host* host = demu_folder_create(app.alloc);
	if (host == NULL)
	{
		return 1;
	}
	dos_folder_host_set_verbose(host, o->trace);
	dos_folder_host_set_log(host, print_host_line);
	dos_machine* m = demu_machine_create(app.alloc);
	if (m == NULL)
	{
		no_machine();
		dos_folder_host_destroy(host, app.alloc);
		return 1;
	}
	bool started = false;
	if (is_directory)
	{
		started = start_shell(m, host, o);
	}
	else
	{
		drive_path dos_path;
		started = mount_and_load(o->path, host, m, o->command_line, &dos_path);
		if (started)
		{
			dos_machine_set_trace(m, o->trace);
			const dd_string root = dos_folder_host_root(host);
			demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "Running %s from %.*s for %" PRId32 " frames\n", dos_path.text,
			                    demu_width(root.len), demu_chars(root), o->frames));
		}
	}
	bool ran = started;
	if (ran && o->trace_tail > 0)
	{
		ran = trace_tail(m, o);
	}
	else if (ran)
	{
		run_frames(m, o);
	}
	if (ran)
	{
		report_run(m, o);
	}
	dos_machine_destroy(m, app.alloc);
	dos_folder_host_destroy(host, app.alloc);
	return ran ? 0 : 1;
}

/* What the interpreter costs, and so what cpu_hz a 60 Hz frame could afford. */
typedef struct bench_pass
{
	double seconds;
	uint64_t instructions;
	uint64_t cycles;
	int32_t frames;
	bool exited;
} bench_pass;

static bench_pass bench_measure(dos_machine* m, double seconds, bool render)
{
	dos_machine_set_render_enabled(m, render);
	const uint64_t instructions = dos_machine_instructions(m);
	const uint64_t cycles = dos_machine_cycles(m);
	const uint64_t start = sys_monotonic_ns();
	bench_pass pass;
	memset(&pass, 0, sizeof pass);
	do
	{
		(void)dos_machine_exec(m, dos_machine_cycles_per_frame(m));
		++pass.frames;
		pass.seconds = (double)(sys_monotonic_ns() - start) / 1e9;
	} while (pass.seconds < seconds && !dos_machine_exited(m));
	pass.instructions = dos_machine_instructions(m) - instructions;
	pass.cycles = dos_machine_cycles(m) - cycles;
	pass.exited = dos_machine_exited(m);
	return pass;
}

static void bench_report(const char* label, const bench_pass* pass, uint32_t cpu_hz)
{
	char line[256];
	const double rate = pass->seconds > 0 ? (double)pass->cycles / pass->seconds : 0;
	const int n = snprintf(line, sizeof line, "  %-12s %10.1f M %11.1f %10.1fx %14.1f\n", label,
	                       pass->seconds > 0 ? (double)pass->instructions / pass->seconds / 1e6 : 0, rate / 1e6,
	                       cpu_hz > 0 ? rate / (double)cpu_hz : 0,
	                       pass->instructions > 0 ? (double)pass->cycles / (double)pass->instructions : 0);
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line), n);
}

/* What --bench is asked to do. */
typedef struct bench_options
{
	const char* path;
	const char* command_line;
	double seconds;
	int32_t warmup;
	uint32_t cpu_hz;
} bench_options;

/* The passes: 0, or 1 when the program ended before there was anything to measure. */
static uint8_t bench_passes(dos_machine* m, dos_folder_host* host, const char* dos_path, const bench_options* o)
{
	char line[DEMU_PATH_MAX + 128];
	if (o->cpu_hz > 0)
	{
		dos_machine_set_cpu_hz(m, o->cpu_hz);
	}
	const uint32_t cpu_hz = dos_machine_cpu_hz(m);
	const dd_string root = dos_folder_host_root(host);
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "Benchmarking %s from %.*s\n", dos_path, demu_width(root.len),
	                    demu_chars(root)));
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "  warmup %" PRId32 " frames, %.1f s per pass, cpu_hz %" PRIu32 "\n\n",
	                    o->warmup, o->seconds, cpu_hz));
	for (int32_t frame = 0; frame < o->warmup && !dos_machine_exited(m); ++frame)
	{
		(void)dos_machine_exec(m, dos_machine_cycles_per_frame(m));
	}
	if (dos_machine_exited(m))
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Program exited during warmup with code %" PRIu32 "\n",
		                    (uint32_t)dos_machine_exit_code(m)));
		return 1;
	}
	say("  pass         instructions/s   guest MHz   real-time   cycles/instr\n");
	const bench_pass full = bench_measure(m, o->seconds, true);
	bench_report("full", &full, cpu_hz);
	bench_pass bare;
	memset(&bare, 0, sizeof bare);
	if (!full.exited)
	{
		bare = bench_measure(m, o->seconds, false);
		bench_report("no render", &bare, cpu_hz);
	}
	dos_machine_set_render_enabled(m, true);

	const double full_rate = full.seconds > 0 ? (double)full.cycles / full.seconds : 0;
	const double bare_rate = bare.seconds > 0 ? (double)bare.cycles / bare.seconds : 0;
	say("\n");
	if (bare_rate > 0)
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "  vga_render is %.0f%% of the frame\n",
		                    (1.0 - full_rate / bare_rate) * 100.0));
	}
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "  sustains 60 fps at cpu_hz = %.1f MHz (%.1fx the configured %.1f MHz)\n",
	                    full_rate / 1e6, full_rate / (double)cpu_hz, (double)cpu_hz / 1e6));
	dos_video_info video;
	dos_machine_video(m, &video);
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line,
	                    "  video mode %02" PRIX32 "h %" PRId32 "x%" PRId32 ", %" PRId32 " frames measured%s\n",
	                    (uint32_t)video.mode, video.width, video.height, full.frames,
	                    full.exited ? ", program exited during the pass" : ""));
	if (dos_machine_error(m)->text[0] != 0)
	{
		say_error(m, "  first problem: ");
	}
	return 0;
}

static uint8_t run_bench(const bench_options* o)
{
	dos_folder_host* host = demu_folder_create(app.alloc);
	if (host == NULL)
	{
		return 1;
	}
	dos_machine* m = demu_machine_create(app.alloc);
	if (m == NULL)
	{
		no_machine();
		dos_folder_host_destroy(host, app.alloc);
		return 1;
	}
	drive_path dos_path;
	uint8_t code = 1;
	if (mount_and_load(o->path, host, m, o->command_line, &dos_path))
	{
		code = bench_passes(m, host, dos_path.text, o);
	}
	dos_machine_destroy(m, app.alloc);
	dos_folder_host_destroy(host, app.alloc);
	return code;
}

static void usage(void)
{
	say("demu - DOS program runner, debugger and C compiler (libdos)\n\n"
	    "  demu --cc <file.c> [file.c ...] [options]\n"
	    "                                    compile C to a DOS program with ddc\n"
	    "  demu --ccbench <file.c> [file.c ...] [options]\n"
	    "                                    compile, run, and report size and work\n"
	    "  demu --info <file>                describe a DOS executable\n"
	    "  demu --disasm <file> [count]      disassemble from the entry point\n"
	    "  demu --run <file> [options]       run headlessly\n"
	    "  demu --run <folder> --args \"dir\"  mount a folder and use the shell\n"
	    "  demu --bench <file> [options]     measure interpreter throughput\n\n"
	    "Run options:\n"
	    "  --frames <n>    how many 60 Hz frames to run (default 600)\n"
	    "  --screen        print the text screen afterwards\n"
	    "  --state         print registers, memory and a disassembly window\n"
	    "  --trace         report DOS and BIOS calls as they happen\n"
	    "  --trace-tail n  print the last n instructions executed\n"
	    "  --bmp <file>    write the final frame as a bitmap\n"
	    "  --wav <file>    write the audio the program produced\n"
	    "  --keys <text>   type these keys as it runs, one every --key-delay frames\n"
	    "  --key-delay <n> frames between typed keys (default 60)\n"
	    "  --args <text>   command line to hand to the program\n\n"
	    "Bench options:\n"
	    "  --seconds <n>   wall clock per pass (default 3)\n"
	    "  --warmup <n>    frames to run before measuring (default 300)\n"
	    "  --cpu-hz <n>    emulated clock to measure at (default 8000000)\n\n"
	    "Compiler options, for --cc and --ccbench:\n"
	    "  -o <file>       where --cc writes the program (default the first source, .COM/.EXE)\n"
	    "  -I <dir>        look there for an #include\n"
	    "  -D name[=value] define a macro\n"
	    "  -O<n>           0 to 3; 2 unless given\n"
	    "  --cpu <n>       8086 or 386; still 16-bit DOS code\n"
	    "  --format <fmt>  com (default) or exe (small model MZ; also inferred from -o *.exe)\n"
	    "  --stack <bytes> the stack above the program, 256 to 61440 (default 2048)\n"
	    "  --map           with --cc, list what each function cost, largest first\n\n");
	demu_runner_usage();
	demu_boot_usage();
}

static bool is(const char* text, const char* literal)
{
	return strcmp(text, literal) == 0;
}

static uint8_t bench_command(demu_texts args)
{
	bench_options o;
	memset(&o, 0, sizeof o);
	o.path = args.p[2];
	o.command_line = "";
	o.seconds = 3.0;
	o.warmup = 300;
	for (size_t i = 3; i < args.len; ++i)
	{
		const bool value = i + 1 < args.len;
		if (is(args.p[i], "--seconds") && value)
		{
			o.seconds = demu_atof(args.p[++i]);
		}
		else if (is(args.p[i], "--warmup") && value)
		{
			o.warmup = demu_atoi(args.p[++i]);
		}
		else if (is(args.p[i], "--cpu-hz") && value)
		{
			o.cpu_hz = (uint32_t)demu_atoi(args.p[++i]);
		}
		else if (is(args.p[i], "--args") && value)
		{
			o.command_line = args.p[++i];
		}
	}
	return run_bench(&o);
}

static uint8_t run_command(demu_texts args)
{
	run_options o;
	memset(&o, 0, sizeof o);
	o.path = args.p[2];
	o.command_line = "";
	o.frames = 600;
	o.key_delay = 60;
	for (size_t i = 2; i < args.len; ++i)
	{
		const char* option = args.p[i];
		const bool value = i + 1 < args.len;
		if (is(option, "--frames") && value)
		{
			o.frames = demu_atoi(args.p[++i]);
		}
		else if (is(option, "--screen"))
		{
			o.screen = true;
		}
		else if (is(option, "--trace"))
		{
			o.trace = true;
		}
		else if (is(option, "--state"))
		{
			o.state = true;
		}
		else if (is(option, "--trace-tail") && value)
		{
			o.trace_tail = demu_atoi(args.p[++i]);
		}
		else if (is(option, "--bmp") && value)
		{
			o.bmp_path = args.p[++i];
		}
		else if (is(option, "--wav") && value)
		{
			o.wav_path = args.p[++i];
		}
		else if (is(option, "--keys") && value)
		{
			o.keys = args.p[++i];
		}
		else if (is(option, "--key-delay") && value)
		{
			o.key_delay = demu_atoi(args.p[++i]);
		}
		else if (is(option, "--args") && value)
		{
			o.command_line = args.p[++i];
		}
	}
	o.key_delay = o.key_delay < 2 ? 2 : o.key_delay;
	return run_program(&o);
}

static uint8_t demu_main(demu_texts args)
{
	if (args.len < 2)
	{
		usage();
		return 1;
	}
	const char* command = args.p[1];
	/* Without a -- subcommand, the syntax is demu [options] program [arguments]. */
	if (command[0] != '-' || command[1] != '-')
	{
		return demu_run_dos_program(demu_texts_from(args, 1), app.alloc);
	}
	if (is(command, "--cc") || is(command, "--ccbench"))
	{
		return demu_cc_command(demu_texts_from(args, 2), is(command, "--cc"), app.alloc);
	}
	if (is(command, "--info") && args.len > 2)
	{
		return demu_show_info(args.p[2], app.alloc);
	}
	if (is(command, "--disasm") && args.len > 2)
	{
		return disassemble_file(args.p[2], args.len > 3 ? demu_atoi(args.p[3]) : 32);
	}
	if (is(command, "--boot"))
	{
		return demu_run_boot(demu_texts_from(args, 2), app.alloc);
	}
	if (is(command, "--bench") && args.len > 2)
	{
		return bench_command(args);
	}
	if (is(command, "--run") && args.len > 2)
	{
		return run_command(args);
	}
	usage();
	return 1;
}

/* The command line as NUL-terminated UTF-8 in arena: sys's, which is UTF-8 on Windows too, or what main was given
   where sys cannot say. */
static bool arguments(int argc, char** argv, dd_arena* arena, demu_texts* out)
{
	dd_view_string list;
	if (sys_command_line(arena, &list) == DD_OK)
	{
		const char** texts = (const char**)dd_arena_array(arena, list.len != 0 ? list.len : 1, sizeof(char*),
		                                                  _Alignof(char*));
		for (size_t i = 0; texts != NULL && i < list.len; ++i)
		{
			texts[i] = (const char*)dd_arena_string(arena, list.p[i]).p;
		}
		if (texts == NULL || arena->failed)
		{
			return false;
		}
		out->p = texts;
		out->len = list.len;
		return true;
	}
	const size_t count = argc > 0 ? (size_t)argc : 0;
	const char** texts = (const char**)dd_arena_array(arena, count != 0 ? count : 1, sizeof(char*), _Alignof(char*));
	if (texts == NULL)
	{
		return false;
	}
	for (size_t i = 0; i < count; ++i)
	{
		texts[i] = argv[i];
	}
	out->p = texts;
	out->len = count;
	return true;
}

int main(int argc, char** argv)
{
	app.alloc = sys_heap_allocator();
	app.windows = dd_string_eq(sys_os_name(), dd_string_cstr("Windows"));
	dd_arena arena;
	dd_arena_init_growable(&arena, app.alloc, 0);
	demu_texts args;
	uint8_t code = 1;
	if (arguments(argc, argv, &arena, &args))
	{
		code = demu_main(args);
	}
	else
	{
		demu_write(SYS_STREAM_ERR, dd_string_cstr("demu: no memory for the command line\n"));
	}
	dd_arena_free(&arena);
	return code;
}
