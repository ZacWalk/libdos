/* libdos by Zac Walker
 *
 * dimg: a bootable DOS disk image from a directory of DOS binaries - a floppy, or a hard disk partitioned and formatted
 * as FDISK and FORMAT would leave it - and the volumes and files on one, listed or copied out. The images are
 * libdos/disk-image.h's; this is the files and the command line. Its memory comes from sys's heap: what a command reads
 * and builds lives in one arena, freed whole when it ends, and the library's reports, volume lists and listings are
 * packed blocks, each freed with its one call. The command line is read through sys, as UTF-8 on every system. */

#include "dimg.h"

#include "libdos/disk-image.h"

#include "libdesktop/base/check.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* The longest path dimg builds, its NUL included. */
	PATH_ROOM = 4096,
	/* A name the system can hold fits in this. */
	NAME_ROOM = 1024,
	/* Where EXE2BIN left the boot sector in MSBOOT.BIN, and FDISK's master boot record in FDBOOT.BIN. */
	BOOT_SECTOR_AT = 0x7c00,
	MASTER_BOOT_AT = 0x600
};

/* sys's clock counts 100 ns from 1601; dimg's times are seconds from 1970. */
static const int64_t TICKS_PER_SECOND = 10000000;
static const int64_t SECONDS_1601_TO_1970 = INT64_C(11644473600);

/* NUL-terminated UTF-8 texts: the command line's arguments, or a list made of some of them. */
typedef struct dimg_texts
{
	const char** p;
	size_t len;
} dimg_texts;

/* What a command works with: the allocator, how the host writes paths, its arena, and the paths it makes, too large
   for a frame. */
typedef struct dimg_app
{
	const dd_allocator* alloc;
	bool windows;
	dd_arena arena;
	char path[PATH_ROOM];
	uint8_t names[NAME_ROOM];
} dimg_app;

static dimg_app app;

/* ---- Output and text ---------------------------------------------------------------------------------------- */

static void write_text(sys_stream stream, dd_string text)
{
	if (text.len != 0)
	{
		/* A stream that cannot be written has nowhere to say so. */
		(void)sys_console_write_text(stream, text, NULL);
	}
}

/* Writes what snprintf made in buffer, cut to the buffer when it did not fit: made is snprintf's answer. */
static void print(sys_stream stream, dd_view_u8 buffer, int made)
{
	if (made > 0 && buffer.len != 0)
	{
		write_text(stream, dd_string_make(buffer.p, (size_t)made < buffer.len ? (size_t)made : buffer.len - 1));
	}
}

static void say(sys_stream stream, const char* text)
{
	write_text(stream, dd_string_cstr(text));
}

static int width_of(size_t length)
{
	return length < (size_t)INT_MAX ? (int)length : INT_MAX;
}

static const char* chars_of(dd_string text)
{
	return text.p != NULL ? (const char*)text.p : "";
}

static bool is(const char* text, const char* literal)
{
	return strcmp(text, literal) == 0;
}

static char upper(char c)
{
	return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static bool is_digit(char c)
{
	return c >= '0' && c <= '9';
}

static bool parse_unsigned(const char* text, uint64_t* out)
{
	if (!is_digit(*text))
	{
		return false;
	}
	uint64_t value = 0;
	for (; *text != 0; ++text)
	{
		if (!is_digit(*text))
		{
			return false;
		}
		const uint64_t digit = (uint64_t)(*text - '0');
		if (value > (UINT64_MAX - digit) / 10)
		{
			return false;
		}
		value = value * 10 + digit;
	}
	*out = value;
	return true;
}

static bool same_name(dd_string a, const char* b)
{
	const size_t length = strlen(b);
	if (a.len != length)
	{
		return false;
	}
	for (size_t i = 0; i < length; ++i)
	{
		if (upper((char)a.p[i]) != upper(b[i]))
		{
			return false;
		}
	}
	return true;
}

/* ---- Files -------------------------------------------------------------------------------------------------- */

/* Opens a host input, never a destination. */
static bool open_file(const char* path, sys_file* file)
{
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = SYS_ACCESS_READ;
	mode.disposition = SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	memset(file, 0, sizeof *file);
	return sys_file_open(dd_string_cstr(path), mode, file, NULL) == DD_OK;
}

/* The whole of a file, in the arena: false when it cannot be opened or read. An empty file is read, as nothing. */
static bool read_file(const char* path, dd_view_u8* data)
{
	sys_file file;
	if (!open_file(path, &file))
	{
		return false;
	}
	uint64_t size = 0;
	bool read = sys_file_size(&file, &size, NULL) == DD_OK && (uint64_t)(size_t)size == size;
	uint8_t* bytes = read && size != 0 ? (uint8_t*)dd_arena_alloc_uninit(&app.arena, (size_t)size, 8) : NULL;
	size_t done = 0;
	if (read && size != 0)
	{
		read = bytes != NULL &&
		       sys_file_read_at(&file, 0, dd_slice_u8_make(bytes, (size_t)size), &done, NULL) == DD_OK && done == size;
	}
	sys_file_close(&file);
	*data = dd_view_u8_make(bytes, read ? done : 0);
	return read;
}

typedef struct output_stage
{
	sys_file file;
	dd_string path;
	uint8_t storage[PATH_ROOM + 32];
} output_stage;

static dd_status output_open(output_stage* stage, const char* target, dd_error* error)
{
	const dd_status status = sys_temp_file_beside(dd_string_cstr(target), (dd_string)DD_STR(".dimg-"),
	                                              dd_slice_of(stage->storage, sizeof stage->storage), &stage->path,
	                                              &stage->file, error);
	return status != DD_OK && error->text[0] == 0 ? dd_fail(error, status, dd_status_name(status)) : status;
}

static bool output_finish(output_stage* stage, const char* target, dd_status status, dd_error* error)
{
	if (status == DD_OK)
	{
		status = sys_file_flush(&stage->file, error);
	}
	sys_file_close(&stage->file);
	if (status == DD_OK)
	{
		status = sys_path_replace(stage->path, dd_string_cstr(target), error);
	}
	if (status != DD_OK && sys_path_delete(stage->path, NULL) != DD_OK)
	{
		say(SYS_STREAM_ERR, "Warning: could not remove temporary output ");
		write_text(SYS_STREAM_ERR, stage->path);
		say(SYS_STREAM_ERR, "\n");
	}
	if (status != DD_OK && error->text[0] == 0)
	{
		(void)dd_fail(error, status, dd_status_name(status));
	}
	return status == DD_OK;
}

static void output_error(const char* target, const dd_error* error)
{
	char line[PATH_ROOM + 300];
	const int n = snprintf(line, sizeof line, "Error: cannot write '%s': %s\n", target, error->text);
	print(SYS_STREAM_ERR, dd_view_of(line, sizeof line), n);
}

static bool output_write(const char* target, dd_view_u8 bytes)
{
	output_stage stage;
	dd_error error = {0};
	if (output_open(&stage, target, &error) == DD_OK)
	{
		size_t done = 0;
		dd_status status = bytes.len == 0 ? DD_OK : sys_file_write_at(&stage.file, 0, bytes, &done, &error);
		if (status == DD_OK && done != bytes.len)
		{
			status = dd_fail(&error, DD_IO, (dd_string)DD_STR("short write"));
		}
		if (output_finish(&stage, target, status, &error))
		{
			return true;
		}
	}
	output_error(target, &error);
	return false;
}

/* folder and name as one path, with the host's separator between them unless folder ends with one, into app.path. */
static void join_path(const char* folder, const char* name)
{
	const size_t length = strlen(folder);
	const char last = (char)(length != 0 ? folder[length - 1] : 0);
	const bool separated = length == 0 || last == '/' ||
	                       (app.windows && (last == '\\' || (last == ':' && length == 2)));
	(void)snprintf(app.path, sizeof app.path, "%s%s%s", folder, separated ? "" : (app.windows ? "\\" : "/"), name);
}

/* A file in the directory of DOS binaries, found whatever the case of its name where names have one, into app.path:
   the name as it is spelt when nothing matches. */
static const char* join(const char* directory, const char* name)
{
	const char* folder = directory[0] != 0 ? directory : ".";
	join_path(folder, name);
	sys_file_info info;
	if (sys_path_info(dd_string_cstr(app.path), &info, NULL) == DD_OK)
	{
		return app.path;
	}
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(dd_string_cstr(folder), &it, NULL) != DD_OK)
	{
		return app.path;
	}
	for (;;)
	{
		sys_dir_entry entry;
		memset(&entry, 0, sizeof entry);
		size_t count = 0;
		if (sys_dir_next(&it, (sys_dir_entries){&entry, 1}, dd_slice_u8_make(app.names, sizeof app.names), &count,
		                 NULL) != DD_OK ||
		    count == 0)
		{
			break;
		}
		if (same_name(entry.name, name))
		{
			join_path(folder, chars_of(entry.name));
			break;
		}
	}
	sys_dir_close(&it);
	return app.path;
}

/* A copy of text in the arena, NUL-terminated: empty when there is no memory. */
static const char* keep(const char* text)
{
	const dd_string copy = dd_arena_string(&app.arena, dd_string_cstr(text));
	return copy.p != NULL ? (const char*)copy.p : "";
}

/* 512 bytes of boot code at offset in a binary EXE2BIN made, into out, which holds them: the boot sector is linked at
   7C00h and FDISK's master boot record at 600h. */
static bool read_boot_code(const char* directory, const char* name, size_t offset, dd_slice_u8 out)
{
	const char* path = keep(join(directory, name));
	dd_view_u8 data = dd_view_u8_make(NULL, 0);
	const bool got = read_file(path, &data);
	dd_reader file = dd_reader_make(data);
	dd_read_seek(&file, offset);
	const dd_view_u8 code = dd_read_bytes(&file, DOS_DISK_SECTOR_SIZE);
	dd_reader sector = dd_reader_make(code);
	dd_read_seek(&sector, 510);
	const uint16_t signature = dd_read_u16le(&sector); /* 55h AAh */
	if (!got || file.failed || sector.failed || signature != 0xaa55)
	{
		char line[PATH_ROOM + 64];
		print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		      snprintf(line, sizeof line, "Error: no boot record at offset 0x%zX in '%s'\n", offset, path));
		return false;
	}
	LD_CHECK(out.len >= DOS_DISK_SECTOR_SIZE);
	memcpy(out.p, code.p, DOS_DISK_SECTOR_SIZE);
	return true;
}

/* ---- Dates -------------------------------------------------------------------------------------------------- */

/* The date of a day counted from 1970-01-01: the civil calendar's, as Howard Hinnant's algorithm works it out. */
static void date_of_day(int64_t day, int64_t* year, uint32_t* month, uint32_t* date)
{
	const int64_t z = day + 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const uint64_t of_era = (uint64_t)(z - era * 146097);
	const uint64_t year_of_era = (of_era - of_era / 1460 + of_era / 36524 - of_era / 146096) / 365;
	const uint64_t of_year = of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
	const uint64_t shifted = (5 * of_year + 2) / 153;
	*date = (uint32_t)(of_year - (153 * shifted + 2) / 5 + 1);
	*month = (uint32_t)(shifted < 10 ? shifted + 3 : shifted - 9);
	*year = (int64_t)year_of_era + era * 400 + (*month <= 2 ? 1 : 0);
}

/* The DOS date and time of a moment in seconds from 1970, as the clock it was read by shows it, and the serial number
   every volume starts from. */
static dos_disk_stamp make_stamp(int64_t seconds, uint32_t serial)
{
	const int64_t day = seconds >= 0 ? seconds / 86400 : (seconds - 86399) / 86400;
	const int64_t within = seconds - day * 86400;
	int64_t year = 0;
	uint32_t month = 0;
	uint32_t date = 0;
	date_of_day(day, &year, &month, &date);
	const uint32_t hour = (uint32_t)(within / 3600);
	const uint32_t minute = (uint32_t)(within / 60 % 60);
	const uint32_t second = (uint32_t)(within % 60);
	dos_disk_stamp stamp;
	memset(&stamp, 0, sizeof stamp);
	stamp.time = (uint16_t)((hour & 0x1f) << 11 | (minute & 0x3f) << 5 | (second / 2 & 0x1f));
	stamp.date = (uint16_t)(((uint32_t)(year - 1980) & 0x7f) << 9 | (month & 0x0f) << 5 | (date & 0x1f));
	stamp.serial = serial;
	return stamp;
}

/* The stamp of now: the local time's date and time, and the UTC seconds as the serial number. */
static dos_disk_stamp stamp_now(void)
{
	const int64_t utc = sys_utc_now();
	int64_t local = utc;
	if (sys_utc_to_local(utc, &local) != DD_OK)
	{
		local = utc;
	}
	const int64_t utc_seconds = utc / TICKS_PER_SECOND - SECONDS_1601_TO_1970;
	return make_stamp(local / TICKS_PER_SECOND - SECONDS_1601_TO_1970, (uint32_t)utc_seconds);
}

/* ---- Making an image ---------------------------------------------------------------------------------------- */

typedef struct options
{
	const char* output;
	const char* binaries;
	const char* label;
	dimg_texts extra; /* the files -f adds */
	int32_t floppy_kilobytes;
	dos_disk_layout layout;
	dos_disk_stamp stamp;
	bool system;
	bool verbose;
} options;

static void usage(void)
{
	say(SYS_STREAM_ERR, "dimg - make a bootable DOS disk image, or look inside one\n"
	                    "\n"
	                    "Usage:\n"
	                    "  dimg -o <image> -b <bindir> [options]   make a floppy, or a hard disk with -hd\n"
	                    "  dimg -dir <image>                       list the volumes and the files on them\n"
	                    "  dimg -extract <image> <path> <file>     copy a file out, as C:\\DOS\\FORMAT.COM\n"
	                    "\n"
	                    "Making an image:\n"
	                    "  -o <file>     the image to write\n"
	                    "  -b <dir>      the DOS binaries: MSBOOT.BIN (boot sector at offset 7C00h),\n"
	                    "                FDBOOT.BIN for -hd (master boot record at 600h), IO.SYS,\n"
	                    "                MSDOS.SYS and COMMAND.COM\n"
	                    "  -s <size>     floppy size: 360 or 1440 (default: 360)\n"
	                    "  -f <file>     add a file to the root directory (repeatable)\n"
	                    "  -l <label>    volume label (default: MSDOS4)\n"
	                    "  -nosys        leave out IO.SYS, MSDOS.SYS and COMMAND.COM\n"
	                    "  -t <seconds>  date the files and number the volumes from this time, in\n"
	                    "                seconds since 1970 UTC (default: SOURCE_DATE_EPOCH if set,\n"
	                    "                else the time now)\n"
	                    "  -v            name each file as it is added\n"
	                    "\n"
	                    "Hard disk images:\n"
	                    "  -hd <MB>      a partitioned hard disk of this size instead of a floppy:\n"
	                    "                C: as the primary partition, then logical drives in an\n"
	                    "                extended partition until the disk is full or Z: is reached\n"
	                    "  -p <MB>       largest partition (default and maximum: 2047)\n"
	                    "  -lba          partition types 0Eh and 0Fh instead of 06h and 05h\n"
	                    "  -heads <n>    heads (default 16 up to 504 MB, else 255); 63 sectors/track\n"
	                    "\n"
	                    "IO.SYS and MSDOS.SYS come first in the root directory, as the boot sector\n"
	                    "needs, then the volume label, COMMAND.COM and the files given with -f.\n");
}

/* The hard disk the library writes through: the image file, made sparse before its length is set. */
static dd_status sink_write_at(void* ctx, uint64_t offset, dd_view_u8 data)
{
	sys_file* file = (sys_file*)ctx;
	size_t done = 0;
	const dd_status status = sys_file_write_at(file, offset, data, &done, NULL);
	return status != DD_OK ? status : (done == data.len ? DD_OK : DD_IO);
}

static dd_status sink_resize(void* ctx, uint64_t size)
{
	sys_file* file = (sys_file*)ctx;
	dimg_make_sparse(file);
	return sys_file_set_size(file, size, NULL);
}

static void print_floppy(const options* o, const dos_disk_report* report, size_t file_count)
{
	char line[PATH_ROOM + 64];
	const dos_disk_volume_list volumes = dos_disk_report_volumes(report);
	if (volumes.len == 0)
	{
		return;
	}
	const dos_disk_volume* v = &volumes.p[0];
	const uint32_t used = v->clusters - v->free_clusters;
	print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	      snprintf(line, sizeof line, "Created %" PRId32 " KB floppy: %s\n", o->floppy_kilobytes, o->output));
	print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	      snprintf(line, sizeof line, "  Files: %zu (and the volume label)\n", file_count));
	print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	      snprintf(line, sizeof line, "  Clusters used: %" PRIu32 " / %" PRIu32 " (%" PRIu32 " KB free)\n", used,
	               v->clusters, v->free_clusters * v->sectors_per_cluster * DOS_DISK_SECTOR_SIZE / 1024));
}

static uint8_t make_floppy(const options* o, dd_view_u8 boot, dos_view_disk_file files)
{
	char line[PATH_ROOM + 64];
	const uint32_t kilobytes = (uint32_t)o->floppy_kilobytes;
	const size_t size = dos_disk_floppy_size(kilobytes);
	uint8_t* image = size != 0 ? (uint8_t*)dd_arena_alloc(&app.arena, size, 8) : NULL;
	if (image == NULL)
	{
		say(SYS_STREAM_ERR, "Error: no memory for the floppy\n");
		return 1;
	}
	dd_pack pack = dd_pack_alloc(app.alloc);
	const dos_disk_report* report = NULL;
	dd_error failure;
	memset(&failure, 0, sizeof failure);
	if (dos_disk_build_floppy(kilobytes, boot, files, dd_string_cstr(o->label), o->stamp, &app.arena,
	                          dd_slice_u8_make(image, size), &pack, &report, &failure) != DD_OK)
	{
		print(SYS_STREAM_ERR, dd_view_of(line, sizeof line), snprintf(line, sizeof line, "Error: %s\n", failure.text));
		return 1;
	}
	const bool written = output_write(o->output, dd_view_u8_make(image, size));
	if (written)
	{
		print_floppy(o, report, files.len);
	}
	if (pack.allocated)
	{
		dd_block_free(&report->block, app.alloc);
	}
	return written ? 0 : 1;
}

static void print_hard_disk(const options* o, const dos_disk_report* r)
{
	char line[PATH_ROOM + 128];
	const dos_disk_volume_list volumes = dos_disk_report_volumes(r);
	for (size_t i = 0; i < volumes.len; ++i)
	{
		const dos_disk_volume* v = &volumes.p[i];
		print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		      snprintf(line, sizeof line,
		               "  %c: %5" PRIu64 " MB at sector %10" PRIu64 ", type %02" PRIX32 "h, %2" PRIu32
		               " sectors/cluster\n",
		               (char)v->drive, v->sectors / 2048, v->start, (uint32_t)v->type, v->sectors_per_cluster));
	}
	const uint64_t cylinder = (uint64_t)r->heads * r->sectors_per_track;
	print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	      snprintf(line, sizeof line, "Created %" PRIu64 " MB hard disk: %s\n", r->sectors / 2048, o->output));
	print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	      snprintf(line, sizeof line,
	               "  Geometry: %" PRIu32 " cylinders, %" PRIu32 " heads, %" PRIu32 " sectors/track (%" PRIu64
	               " sectors)\n",
	               r->cylinders, r->heads, r->sectors_per_track, r->sectors));
	print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	      snprintf(line, sizeof line,
	               "  DOSBox:   imgmount 2 \"%s\" -size 512,%" PRIu32 ",%" PRIu32 ",%" PRIu32 " -fs none\n", o->output,
	               r->sectors_per_track, r->heads, r->cylinders));
	if (r->cylinders > 1024)
	{
		print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		      snprintf(line, sizeof line,
		               "  Beyond cylinder 1023: only the first %" PRIu64 " MB are reachable without LBA\n",
		               1024 * cylinder / 2048));
	}
}

static uint8_t make_hard_disk(const options* o, dd_view_u8 boot, dos_view_disk_file files)
{
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	if (!read_boot_code(o->binaries, "fdboot.bin", MASTER_BOOT_AT, dd_slice_of(master, sizeof master)))
	{
		return 1;
	}
	output_stage stage;
	dd_error failure = {0};
	if (output_open(&stage, o->output, &failure) != DD_OK)
	{
		output_error(o->output, &failure);
		return 1;
	}
	dd_file_writer writer;
	memset(&writer, 0, sizeof writer);
	writer.write_at = sink_write_at;
	writer.resize = sink_resize;
	writer.ctx = &stage.file;
	dd_pack pack = dd_pack_alloc(app.alloc);
	const dos_disk_report* report = NULL;
	const dd_status built = dos_disk_build_hard_disk(&o->layout, dd_view_of(master, sizeof master), boot, files,
	                                                 dd_string_cstr(o->label), o->stamp, &app.arena, &writer, &pack,
	                                                 &report, &failure);
	const bool written = output_finish(&stage, o->output, built, &failure);
	if (!written)
	{
		output_error(o->output, &failure);
	}
	else
	{
		print_hard_disk(o, report);
	}
	if (built == DD_OK && pack.allocated)
	{
		dd_block_free(&report->block, app.alloc);
	}
	return written ? 0 : 1;
}

static uint8_t make_image(const options* o)
{
	char line[PATH_ROOM + 64];
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	if (!read_boot_code(o->binaries, "MSBOOT.BIN", BOOT_SECTOR_AT, dd_slice_of(boot, sizeof boot)))
	{
		return 1;
	}
	/* IO.SYS and MSDOS.SYS lead, as the boot sector needs, then COMMAND.COM and the files -f adds. The files borrow
	   their names and their bytes from the arena. */
	static const char* const system_files[] = {"io.sys", "msdos.sys", "command.com"};
	const size_t system_count = o->system ? sizeof system_files / sizeof system_files[0] : 0;
	const size_t count = system_count + o->extra.len;
	dos_disk_file* files = (dos_disk_file*)dd_arena_array(&app.arena, count != 0 ? count : 1, sizeof(dos_disk_file),
	                                                      _Alignof(dos_disk_file));
	if (files == NULL)
	{
		say(SYS_STREAM_ERR, "Error: no memory for the files\n");
		return 1;
	}
	for (size_t i = 0; i < count; ++i)
	{
		const char* path = i < system_count ? keep(join(o->binaries, system_files[i])) : o->extra.p[i - system_count];
		dd_view_u8 data;
		if (!read_file(path, &data))
		{
			print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, "Error: cannot open '%s'\n", path));
			return 1;
		}
		if (o->verbose)
		{
			print(SYS_STREAM_OUT, dd_view_of(line, sizeof line), snprintf(line, sizeof line, "Adding %s\n", path));
		}
		files[i].name = dd_string_cstr(path);
		files[i].data = data;
		files[i].system = o->system && i < 2;
	}
	const dos_view_disk_file list = {files, count};
	const dd_view_u8 boot_sector = dd_view_of(boot, sizeof boot);
	return o->layout.megabytes == 0 ? make_floppy(o, boot_sector, list) : make_hard_disk(o, boot_sector, list);
}

/* ---- Reading an image --------------------------------------------------------------------------------------- */

static uint64_t source_size(void* ctx)
{
	uint64_t size = 0;
	return sys_file_size((const sys_file*)ctx, &size, NULL) == DD_OK ? size : 0;
}

static dd_status source_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	return sys_file_read_at((const sys_file*)ctx, offset, out, got, NULL) == DD_OK ? DD_OK : DD_IO;
}

/* An image opened to read: the file, and the reader the library reads it through, whose ctx is the file. */
typedef struct image_source
{
	sys_file file;
	dd_file_reader reader;
	const dos_disk_volumes* volumes;
	bool volumes_allocated;
} image_source;

/* The image's volumes, each with the letter DOS would give it: false, having said why, when it cannot be read. */
static bool open_image(const char* path, image_source* source)
{
	char line[PATH_ROOM + 300];
	memset(source, 0, sizeof *source);
	if (!open_file(path, &source->file))
	{
		print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		      snprintf(line, sizeof line, "Error: cannot open '%s'\n", path));
		return false;
	}
	source->reader.size = source_size;
	source->reader.read_at = source_read_at;
	source->reader.ctx = &source->file;
	dd_pack pack = dd_pack_alloc(app.alloc);
	dd_error error;
	memset(&error, 0, sizeof error);
	if (dos_disk_read_volumes(&source->reader, &app.arena, &pack, &source->volumes, &error) != DD_OK)
	{
		print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		      snprintf(line, sizeof line, "Error: %s: %s\n", path, error.text));
		sys_file_close(&source->file);
		return false;
	}
	source->volumes_allocated = pack.allocated;
	return true;
}

static void close_image(image_source* source)
{
	if (source->volumes_allocated)
	{
		dd_block_free(&source->volumes->block, app.alloc);
	}
	sys_file_close(&source->file);
	memset(source, 0, sizeof *source);
}

/* A volume's files, each with its size or <DIR>, its date and its attributes: false when they cannot be read. */
static bool list_volume(image_source* source, const dos_disk_volume* v)
{
	char line[PATH_ROOM + 128];
	dd_pack pack = dd_pack_alloc(app.alloc);
	const dos_disk_listing* listing = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (dos_disk_list(&source->reader, v, &app.arena, &pack, &listing, &error) != DD_OK)
	{
		print(SYS_STREAM_ERR, dd_view_of(line, sizeof line), snprintf(line, sizeof line, "Error: %s\n", error.text));
		return false;
	}
	const dos_disk_entry_list rows = dos_disk_listing_entries(listing);
	for (size_t i = 0; i < rows.len; ++i)
	{
		const dos_disk_entry* e = &rows.p[i];
		const dd_string path = dos_disk_entry_path(listing, e);
		char size[16];
		if ((e->attributes & 0x10) != 0)
		{
			(void)snprintf(size, sizeof size, "     <DIR> ");
		}
		else
		{
			(void)snprintf(size, sizeof size, "%10" PRIu32 " ", e->size);
		}
		const uint32_t date = e->date;
		const uint32_t time = e->time;
		print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		      snprintf(line, sizeof line,
		               "  %-40.*s %s%04" PRIu32 "-%02" PRIu32 "-%02" PRIu32 " %02" PRIu32 ":%02" PRIu32 " %c%c%c%c\n",
		               width_of(path.len), chars_of(path), size, 1980 + (date >> 9), date >> 5 & 15, date & 31,
		               time >> 11, time >> 5 & 63, (e->attributes & 0x01) != 0 ? 'R' : '-',
		               (e->attributes & 0x02) != 0 ? 'H' : '-', (e->attributes & 0x04) != 0 ? 'S' : '-',
		               (e->attributes & 0x20) != 0 ? 'A' : '-'));
	}
	say(SYS_STREAM_OUT, "\n");
	if (pack.allocated)
	{
		dd_block_free(&listing->block, app.alloc);
	}
	return true;
}

static uint8_t list_image(const char* path)
{
	char line[PATH_ROOM + 128];
	image_source source;
	if (!open_image(path, &source))
	{
		return 1;
	}
	uint8_t result = 0;
	const dos_disk_volume_list list = dos_disk_volumes_list(source.volumes);
	for (size_t i = 0; i < list.len; ++i)
	{
		const dos_disk_volume* v = &list.p[i];
		const dd_string label = dos_disk_volume_label(&source.volumes->block, v);
		if (v->drive != 0)
		{
			print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, "Volume %c: ", (char)v->drive));
		}
		else
		{
			print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, "Partition type %02" PRIX32 "h, no DOS drive: ", (uint32_t)v->type));
		}
		if (v->formatted == 0)
		{
			print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, "not FAT12 or FAT16, %" PRIu64 " MB at sector %" PRIu64 "\n\n",
			               v->sectors / 2048, v->start));
			continue;
		}
		const uint64_t cluster_bytes = (uint64_t)v->sectors_per_cluster * DOS_DISK_SECTOR_SIZE;
		print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		      snprintf(line, sizeof line, "%.*s, %s", label.len != 0 ? width_of(label.len) : 8,
		               label.len != 0 ? chars_of(label) : "no label", v->fat16 != 0 ? "FAT16" : "FAT12"));
		if (v->type != 0 && v->drive != 0)
		{
			print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, " type %02" PRIX32 "h", (uint32_t)v->type));
		}
		print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		      snprintf(line, sizeof line, ", %" PRIu64 " KB at sector %" PRIu64 ", %" PRIu64 " KB free\n",
		               v->sectors / 2, v->start, v->free_clusters * cluster_bytes / 1024));
		if (!list_volume(&source, v))
		{
			result = 1;
		}
	}
	close_image(&source);
	return result;
}

/* Copies a file out of the image: a path with no drive is on the first lettered volume, A: or C:. */
static uint8_t extract_file(const char* path, const char* name, const char* target)
{
	char line[PATH_ROOM + 300];
	image_source source;
	if (!open_image(path, &source))
	{
		return 1;
	}
	const char* inside = name;
	char letter = 0;
	if (name[0] != 0 && name[1] == ':')
	{
		letter = upper(name[0]);
		inside = name + 2;
	}
	const dos_disk_volume_list list = dos_disk_volumes_list(source.volumes);
	const dos_disk_volume* volume = NULL;
	for (size_t i = 0; i < list.len && volume == NULL; ++i)
	{
		if (list.p[i].drive != 0 && (letter == 0 || list.p[i].drive == (uint8_t)letter))
		{
			volume = &list.p[i];
		}
	}
	if (volume == NULL || volume->formatted == 0)
	{
		if (volume != NULL)
		{
			print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, "Error: drive %c: in '%s' is not formatted\n", (char)volume->drive,
			               path));
		}
		else if (letter != 0)
		{
			print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, "Error: '%s' has no drive %c:\n", path, letter));
		}
		else
		{
			print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, "Error: '%s' has no DOS drive\n", path));
		}
		close_image(&source);
		return 1;
	}
	/* The file's size is asked for first, then its bytes go into the arena. */
	dd_error error;
	memset(&error, 0, sizeof error);
	size_t size = 0;
	dd_status status = dos_disk_read_file(&source.reader, volume, dd_string_cstr(inside), &app.arena,
	                                      dd_slice_u8_make(NULL, 0), &size, &error);
	uint8_t* bytes = NULL;
	if (status == DD_TOO_SMALL)
	{
		bytes = (uint8_t*)dd_arena_alloc_uninit(&app.arena, size, 8);
		status = bytes == NULL ? dd_fail(&error, DD_NO_MEMORY, dd_string_cstr("no memory for the file"))
		                       : dos_disk_read_file(&source.reader, volume, dd_string_cstr(inside), &app.arena,
		                                            dd_slice_u8_make(bytes, size), &size, &error);
	}
	close_image(&source);
	if (status != DD_OK)
	{
		print(SYS_STREAM_ERR, dd_view_of(line, sizeof line), snprintf(line, sizeof line, "Error: %s\n", error.text));
		return 1;
	}
	return output_write(target, dd_view_u8_make(bytes, size)) ? 0 : 1;
}

/* ---- The command line --------------------------------------------------------------------------------------- */

/* SOURCE_DATE_EPOCH, when it is set to something: the seconds it says. */
static bool source_date_epoch(uint64_t* when, bool* fixed)
{
	uint8_t storage[32];
	dd_string value;
	const dd_status status = sys_env_get(dd_string_cstr("SOURCE_DATE_EPOCH"), dd_slice_of(storage, sizeof storage),
	                                     &value, NULL, NULL);
	if (status == DD_NOT_FOUND || (status == DD_OK && value.len == 0))
	{
		return true;
	}
	*fixed = true;
	return status == DD_OK && parse_unsigned(chars_of(value), when);
}

/* Reads the options: 0 to make the image, 2 to stop with 0 (-h), or 1 having said why it will not do. */
static uint8_t parse_options(dimg_texts args, options* o, uint64_t* when, bool* fixed)
{
	char line[PATH_ROOM + 64];
	const char** argv = args.p;
	for (size_t i = 1; i < args.len; ++i)
	{
		const char* arg = argv[i];
		const bool value = i + 1 < args.len;
		if (is(arg, "-o") && value)
		{
			o->output = argv[++i];
		}
		else if (is(arg, "-b") && value)
		{
			o->binaries = argv[++i];
		}
		else if (is(arg, "-s") && value)
		{
			uint64_t kilobytes;
			if (!parse_unsigned(argv[++i], &kilobytes) || (kilobytes != 360 && kilobytes != 1440))
			{
				say(SYS_STREAM_ERR, "Error: -s must be 360 or 1440\n");
				return 1;
			}
			o->floppy_kilobytes = (int32_t)kilobytes;
		}
		else if (is(arg, "-f") && value)
		{
			o->extra.p[o->extra.len++] = argv[++i];
		}
		else if (is(arg, "-l") && value)
		{
			o->label = argv[++i];
		}
		else if (is(arg, "-hd") && value)
		{
			uint64_t megabytes;
			if (!parse_unsigned(argv[++i], &megabytes) || megabytes < 1 || megabytes > UINT32_MAX)
			{
				say(SYS_STREAM_ERR, "Error: -hd must be a positive size in MB\n");
				return 1;
			}
			o->layout.megabytes = (uint32_t)megabytes;
		}
		else if (is(arg, "-p") && value)
		{
			uint64_t megabytes;
			if (!parse_unsigned(argv[++i], &megabytes) || megabytes < 1 || megabytes > 2047)
			{
				say(SYS_STREAM_ERR, "Error: -p must be 1 to 2047 MB\n");
				return 1;
			}
			o->layout.partition_megabytes = (uint32_t)megabytes;
		}
		else if (is(arg, "-heads") && value)
		{
			uint64_t heads;
			if (!parse_unsigned(argv[++i], &heads) || heads < 1 || heads > 255)
			{
				say(SYS_STREAM_ERR, "Error: -heads must be 1 to 255\n");
				return 1;
			}
			o->layout.heads = (uint32_t)heads;
		}
		else if (is(arg, "-t") && value)
		{
			if (!parse_unsigned(argv[++i], when))
			{
				say(SYS_STREAM_ERR, "Error: -t must be a number of seconds since 1970\n");
				return 1;
			}
			*fixed = true;
		}
		else if (is(arg, "-lba"))
		{
			o->layout.lba_types = true;
		}
		else if (is(arg, "-nosys"))
		{
			o->system = false;
		}
		else if (is(arg, "-v"))
		{
			o->verbose = true;
		}
		else if (is(arg, "-h") || is(arg, "--help"))
		{
			usage();
			return 2;
		}
		else
		{
			print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			      snprintf(line, sizeof line, "Error: unknown option '%s'\n\n", arg));
			usage();
			return 1;
		}
	}
	return 0;
}

static uint8_t dimg_main(dimg_texts args)
{
	if (args.len == 3 && is(args.p[1], "-dir"))
	{
		return list_image(args.p[2]);
	}
	if (args.len == 5 && is(args.p[1], "-extract"))
	{
		return extract_file(args.p[2], args.p[3], args.p[4]);
	}
	options o;
	memset(&o, 0, sizeof o);
	o.label = "MSDOS4";
	o.floppy_kilobytes = 360;
	o.layout.partition_megabytes = 2047; /* the largest volume, capped where FAT16 stops */
	o.system = true;
	o.extra.p = (const char**)dd_arena_array(&app.arena, args.len != 0 ? args.len : 1, sizeof(char*), _Alignof(char*));
	o.extra.len = 0;
	if (o.extra.p == NULL)
	{
		say(SYS_STREAM_ERR, "Error: no memory for the command line\n");
		return 1;
	}
	uint64_t when = 0;
	bool fixed = false;
	const uint8_t parsed = parse_options(args, &o, &when, &fixed);
	if (parsed != 0)
	{
		return parsed == 2 ? 0 : 1;
	}
	if (o.output == NULL || o.binaries == NULL)
	{
		say(SYS_STREAM_ERR, "Error: -o and -b are required\n\n");
		usage();
		return 1;
	}
	if (!fixed && !source_date_epoch(&when, &fixed))
	{
		say(SYS_STREAM_ERR, "Error: SOURCE_DATE_EPOCH must be a number of seconds since 1970\n");
		return 1;
	}
	/* DOS dates run from 1980 to 2107. */
	if (fixed && (when < UINT64_C(315532800) || when > UINT64_C(4354819199)))
	{
		say(SYS_STREAM_ERR, "Error: the time must fall between 1980 and 2107\n");
		return 1;
	}
	o.stamp = fixed ? make_stamp((int64_t)when, (uint32_t)when) : stamp_now();
	return make_image(&o);
}

/* The command line as NUL-terminated UTF-8 in the arena: sys's, or what main was given where sys cannot say. */
static bool arguments(int argc, char** argv, dimg_texts* out)
{
	dd_view_string list;
	if (sys_command_line(&app.arena, &list) == DD_OK)
	{
		const char** texts = (const char**)dd_arena_array(&app.arena, list.len != 0 ? list.len : 1, sizeof(char*),
		                                                  _Alignof(char*));
		for (size_t i = 0; texts != NULL && i < list.len; ++i)
		{
			texts[i] = (const char*)dd_arena_string(&app.arena, list.p[i]).p;
		}
		out->p = texts;
		out->len = list.len;
		return texts != NULL && !app.arena.failed;
	}
	const size_t n = argc > 0 ? (size_t)argc : 0;
	const char** texts = (const char**)dd_arena_array(&app.arena, n != 0 ? n : 1, sizeof(char*), _Alignof(char*));
	for (size_t i = 0; texts != NULL && i < n; ++i)
	{
		texts[i] = argv[i];
	}
	out->p = texts;
	out->len = n;
	return texts != NULL;
}

int main(int argc, char** argv)
{
	app.alloc = sys_heap_allocator();
	app.windows = dd_string_eq(sys_os_name(), dd_string_cstr("Windows"));
	dd_arena_init_growable(&app.arena, app.alloc, 0);
	dimg_texts args;
	uint8_t code = 1;
	if (arguments(argc, argv, &args))
	{
		code = dimg_main(args);
	}
	else
	{
		say(SYS_STREAM_ERR, "Error: no memory for the command line\n");
	}
	dd_arena_free(&app.arena);
	return code;
}
