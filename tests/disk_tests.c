/* libdos by Zac Walker
 *
 * Disk images: floppies and hard disks laid out as DOS 4.0's FORMAT and FDISK lay them out, and the reader that finds
 * the files again; damaged images; the packed results a build, a list of volumes and a listing return - into the
 * caller's buffer, refused as too small with the size needed, from the allocator, and copied and checked - and a
 * file's bytes into the caller's memory; every allocation refused in turn; and dimg's round trip, made with the
 * library alone. A hard disk is built into a sparse image in memory, so a test disk can be gigabytes. */

#include "libdos/disk-image.h"

#include "sectors.h"
#include "suites.h"
#include "support.h"

#include <stdio.h>
#include <string.h>

enum
{
	MOST_VOLUMES = 8,
	MOST_ENTRIES = 16,
	SAMPLE_FILES = 5,
	SAMPLE_BYTES = 3000 + 1500 + 25000 + 600,
	FLOPPY_360 = 368640,
	FLOPPY_1440 = 1474560
};

/* ---- What the tests build from ----------------------------------------------------------------------------- */

typedef struct samples
{
	dos_disk_file files[SAMPLE_FILES];
	uint8_t bytes[SAMPLE_BYTES];
} samples;

static samples sample_storage;
static uint8_t floppy_storage[FLOPPY_1440];
static uint8_t file_storage[65536];

/* The five files: IO.SYS and MSDOS.SYS, system files that lead, then COMMAND.COM, an empty file and one whose name is
   too long. Each byte is its place times 7 plus the file's size. */
static dos_view_disk_file sample_files(void)
{
	static const char* const names[SAMPLE_FILES] = {"bin\\io.sys", "msdos.sys", "command.com", "empty.txt",
	                                                "readme.long"};
	static const size_t sizes[SAMPLE_FILES] = {3000, 1500, 25000, 0, 600};
	static const bool is_system[SAMPLE_FILES] = {true, true, false, false, false};
	samples* s = &sample_storage;
	size_t at = 0;
	for (size_t i = 0; i < SAMPLE_FILES; ++i)
	{
		for (size_t j = 0; j < sizes[i]; ++j)
		{
			s->bytes[at + j] = (uint8_t)(j * 7 + sizes[i]);
		}
		s->files[i].name = dd_string_cstr(names[i]);
		s->files[i].data = dd_view_u8_make(s->bytes + at, sizes[i]);
		s->files[i].system = is_system[i];
		at += sizes[i];
	}
	dos_view_disk_file view;
	view.p = s->files;
	view.len = SAMPLE_FILES;
	return view;
}

static dos_view_disk_file no_files(void)
{
	dos_view_disk_file view;
	view.p = NULL;
	view.len = 0;
	return view;
}

/* A boot record that jumps over its parameter block, as DOS 4.0's does, and a master boot record. */
static void boot_records(uint8_t boot[DOS_DISK_SECTOR_SIZE], uint8_t master[DOS_DISK_SECTOR_SIZE])
{
	static const uint8_t jump[] = {0xeb, 0x3c, 0x90, 'M', 'S', 'D', 'O', 'S', '4', '.', '0'};
	memset(boot, 0, DOS_DISK_SECTOR_SIZE);
	memcpy(boot, jump, sizeof jump);
	boot[510] = 0x55;
	boot[511] = 0xaa;
	memset(master, 0, DOS_DISK_SECTOR_SIZE);
	master[0] = 0xfa;
	master[1] = 0x33;
	master[2] = 0xc0;
	master[510] = 0x55;
	master[511] = 0xaa;
}

/* 1988-06-15 12:34:56, serial 12345678h. */
static dos_disk_stamp sample_stamp(void)
{
	dos_disk_stamp stamp;
	memset(&stamp, 0, sizeof stamp);
	stamp.date = (uint16_t)(8 << 9 | 6 << 5 | 15);
	stamp.time = (uint16_t)(12 << 11 | 34 << 5 | 28);
	stamp.serial = 0x12345678;
	return stamp;
}

static uint32_t le32_at(dd_view_u8 bytes, size_t offset)
{
	if (offset + 4 > bytes.len)
	{
		return 0;
	}
	const uint8_t* p = bytes.p + offset;
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ---- The results, copied out of their blocks ---------------------------------------------------------------- */

typedef struct volume_copy
{
	dos_disk_volume volume;
	char label[16];
} volume_copy;

typedef struct volumes_copy
{
	size_t count;
	volume_copy v[MOST_VOLUMES];
} volumes_copy;

typedef struct report_copy
{
	uint64_t sectors;
	uint32_t cylinders;
	uint32_t heads;
	uint32_t sectors_per_track;
	volumes_copy volumes;
} report_copy;

typedef struct entry_copy
{
	char path[64];
	uint32_t size;
	uint16_t date;
	uint16_t time;
	uint8_t attributes;
} entry_copy;

typedef struct listing_copy
{
	size_t count;
	entry_copy e[MOST_ENTRIES];
} listing_copy;

/* text, cut to fit, NUL-terminated in out. */
static void copy_text(dd_slice_u8 out, dd_string text)
{
	const size_t n = text.len < out.len - 1 ? text.len : out.len - 1;
	if (n != 0)
	{
		memcpy(out.p, text.p, n);
	}
	out.p[n] = 0;
}

static void copy_volumes(const dd_block* block, dos_disk_volume_list list, volumes_copy* out)
{
	memset(out, 0, sizeof *out);
	for (size_t i = 0; i < list.len && i < MOST_VOLUMES; ++i)
	{
		out->v[i].volume = list.p[i];
		copy_text(dd_slice_u8_make((uint8_t*)out->v[i].label, sizeof out->v[i].label),
		          dos_disk_volume_label(block, &list.p[i]));
		out->count = i + 1;
	}
}

static void copy_report(const dos_disk_report* r, report_copy* out)
{
	memset(out, 0, sizeof *out);
	out->sectors = r->sectors;
	out->cylinders = r->cylinders;
	out->heads = r->heads;
	out->sectors_per_track = r->sectors_per_track;
	copy_volumes(&r->block, dos_disk_report_volumes(r), &out->volumes);
}

static bool label_is(const volumes_copy* v, size_t i, const char* label)
{
	return i < v->count && strcmp(v->v[i].label, label) == 0;
}

/* The disk calls, each through its packed result from the test's tally: the result is copied out and freed before
   the call returns. A failure leaves its reason in error, and the copy empty. */
static dd_status build_floppy(dd_test* t, dd_arena* scratch, uint32_t kilobytes, dos_view_disk_file files,
                              const char* label, report_copy* report, dd_error* error)
{
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	memset(report, 0, sizeof *report);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dos_disk_report* result = NULL;
	const dd_status status = dos_disk_build_floppy(kilobytes, dd_view_of(boot, sizeof boot), files, dos_test_str(label),
	                                               sample_stamp(), scratch,
	                                               dd_slice_u8_make(floppy_storage, sizeof floppy_storage), &pack,
	                                               &result, error);
	if (status != DD_OK)
	{
		return status;
	}
	copy_report(result, report);
	dd_block_free(&result->block, t->alloc);
	return DD_OK;
}

static dd_status build_hard_disk(dd_test* t, dd_arena* scratch, const dos_disk_layout* layout, dd_view_u8 master,
                                 dos_view_disk_file files, const char* label, dos_test_sectors* image,
                                 report_copy* report, dd_error* error)
{
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t unused[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, unused);
	memset(report, 0, sizeof *report);
	const dd_file_writer writer = dos_test_sectors_writer(image);
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dos_disk_report* result = NULL;
	const dd_status status = dos_disk_build_hard_disk(layout, master, dd_view_of(boot, sizeof boot), files,
	                                                  dos_test_str(label), sample_stamp(), scratch, &writer, &pack,
	                                                  &result, error);
	if (status != DD_OK)
	{
		return status;
	}
	copy_report(result, report);
	dd_block_free(&result->block, t->alloc);
	return DD_OK;
}

static dd_status read_volumes(dd_test* t, dd_arena* scratch, const dd_file_reader* image, volumes_copy* out,
                              dd_error* error)
{
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dos_disk_volumes* found = NULL;
	memset(out, 0, sizeof *out);
	const dd_status status = dos_disk_read_volumes(image, scratch, &pack, &found, error);
	if (status != DD_OK)
	{
		return status;
	}
	copy_volumes(&found->block, dos_disk_volumes_list(found), out);
	dd_block_free(&found->block, t->alloc);
	return DD_OK;
}

static dd_status list_entries(dd_test* t, dd_arena* scratch, const dd_file_reader* image, const dos_disk_volume* volume,
                              listing_copy* out, dd_error* error)
{
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dos_disk_listing* found = NULL;
	memset(out, 0, sizeof *out);
	const dd_status status = dos_disk_list(image, volume, scratch, &pack, &found, error);
	if (status != DD_OK)
	{
		return status;
	}
	const dos_disk_entry_list list = dos_disk_listing_entries(found);
	for (size_t i = 0; i < list.len && i < MOST_ENTRIES; ++i)
	{
		entry_copy* e = &out->e[i];
		copy_text(dd_slice_u8_make((uint8_t*)e->path, sizeof e->path), dos_disk_entry_path(found, &list.p[i]));
		e->size = list.p[i].size;
		e->date = list.p[i].date;
		e->time = list.p[i].time;
		e->attributes = list.p[i].attributes;
	}
	out->count = list.len;
	dd_block_free(&found->block, t->alloc);
	return DD_OK;
}

/* The listing's paths, each followed by a space - and a directory's by a slash first - in storage. */
static dd_string listing_paths(const listing_copy* l, dd_slice_u8 storage)
{
	char* out = (char*)storage.p;
	size_t at = 0;
	out[0] = '\0';
	for (size_t i = 0; i < l->count && i < MOST_ENTRIES; ++i)
	{
		const int n = snprintf(out + at, storage.len - at, "%s%s ", l->e[i].path,
		                       (l->e[i].attributes & 0x10) != 0 ? "/" : "");
		if (n < 0 || (size_t)n >= storage.len - at)
		{
			break;
		}
		at += (size_t)n;
	}
	return dd_string_make(storage.p, at);
}

static bool lists(const listing_copy* l, const char* path)
{
	for (size_t i = 0; i < l->count && i < MOST_ENTRIES; ++i)
	{
		if (strcmp(l->e[i].path, path) == 0)
		{
			return true;
		}
	}
	return false;
}

/* A file's bytes, into the test's storage. */
static dd_status read_file(dd_arena* scratch, const dd_file_reader* image, const dos_disk_volume* volume,
                           const char* path, dd_view_u8* data, dd_error* error)
{
	size_t size = 0;
	const dd_status status = dos_disk_read_file(image, volume, dos_test_str(path), scratch,
	                                            dd_slice_u8_make(file_storage, sizeof file_storage), &size, error);
	*data = status == DD_OK ? dd_view_u8_make(file_storage, size) : dd_view_u8_make(NULL, 0);
	return status;
}

static bool error_says(const dd_error* error, const char* words)
{
	return dos_test_contains(dd_string_cstr(error->text), words);
}

/* ---- Floppies ------------------------------------------------------------------------------------------------ */

static void test_name_83(dd_test* t)
{
	uint8_t name[11];
	dos_disk_name_83(dos_test_str("dir\\verylongname.text"), dd_slice_u8_make(name, sizeof name));
	DD_EXPECT(t, memcmp(name, "VERYLONGTEX", 11) == 0); /* cut to eight and three, upper case */
	dos_disk_name_83(dos_test_str("a.b.c"), dd_slice_u8_make(name, sizeof name));
	DD_EXPECT(t, memcmp(name, "A.B     C  ", 11) == 0); /* the extension follows the last dot */
	DD_EXPECT_EQ_U64(t, FLOPPY_360, dos_disk_floppy_size(360));
	DD_EXPECT_EQ_U64(t, FLOPPY_1440, dos_disk_floppy_size(1440));
	DD_EXPECT_EQ_U64(t, 0, dos_disk_floppy_size(720));
}

/* A 360 KB floppy: IO.SYS and MSDOS.SYS first, then the label. */
static void test_floppy(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	const dos_view_disk_file files = sample_files();
	const dos_disk_stamp stamp = sample_stamp();
	report_copy report;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, build_floppy(t, &scratch, 360, files, "test disk", &report, &error)))
	{
		dd_arena_free(&scratch);
		return;
	}
	const uint8_t* f = floppy_storage;
	const dd_view_u8 floppy = dd_view_u8_make(floppy_storage, FLOPPY_360);
	/* The parameter block of a 360 KB floppy. */
	DD_EXPECT(t, f[13] == 2 && f[17] == 112 && f[21] == 0xfd && f[22] == 2 && f[24] == 9);
	/* The boot sector names the label and FAT12, and its serial number is the stamp's. */
	DD_EXPECT(t, memcmp(f + 43, "TEST DISK  ", 11) == 0 && memcmp(f + 54, "FAT12   ", 8) == 0);
	DD_EXPECT_EQ_U64(t, 0x12345678, le32_at(floppy, 39));
	const uint8_t* root = f + 5 * DOS_DISK_SECTOR_SIZE;
	DD_EXPECT(t, memcmp(root, "IO      SYS", 11) == 0 && root[11] == 0x07 && root[26] == 2);      /* a system file */
	DD_EXPECT(t, memcmp(root + 32, "MSDOS   SYS", 11) == 0 && root[43] == 0x07 && root[58] == 5); /* follows */
	DD_EXPECT(t, memcmp(root + 64, "TEST DISK  ", 11) == 0 && root[75] == 0x08);                  /* the label */
	DD_EXPECT_EQ_U64(t, stamp.time, (uint32_t)root[86] | (uint32_t)root[87] << 8);                /* is dated */
	/* An empty file has an entry and no cluster. */
	DD_EXPECT(t, memcmp(root + 128, "EMPTY   TXT", 11) == 0 && root[154] == 0 &&
	                 le32_at(floppy, 5 * DOS_DISK_SECTOR_SIZE + 156) == 0);
	/* The FAT holds the media byte and IO.SYS's chain, and both FATs match. */
	const uint8_t* fat = f + DOS_DISK_SECTOR_SIZE;
	DD_EXPECT(t, fat[0] == 0xfd && fat[1] == 0xff && fat[2] == 0xff && fat[3] == 0x03 &&
	                 ((uint32_t)fat[6] | ((uint32_t)fat[7] & 0x0f) << 8) == 0xfff);
	DD_EXPECT(t, memcmp(fat, f + 3 * DOS_DISK_SECTOR_SIZE, 2 * DOS_DISK_SECTOR_SIZE) == 0);
	DD_EXPECT_EQ_U64(t, 1, report.volumes.count);
	DD_EXPECT_EQ_U64(t, 354 - 31, report.volumes.v[0].volume.free_clusters);
	DD_EXPECT_EQ_U64(t, 720, report.sectors);
	dd_arena_free(&scratch);
}

static size_t cluster_at(uint32_t cluster)
{
	return (size_t)(12 + (cluster - 2) * 2) * DOS_DISK_SECTOR_SIZE;
}

static void set_fat12(uint32_t cluster, uint32_t value)
{
	uint8_t* p = floppy_storage + DOS_DISK_SECTOR_SIZE + cluster + cluster / 2;
	if ((cluster & 1) != 0)
	{
		p[0] = (uint8_t)((p[0] & 0x0f) | (value & 0x0f) << 4);
		p[1] = (uint8_t)(value >> 4);
	}
	else
	{
		p[0] = (uint8_t)value;
		p[1] = (uint8_t)((p[1] & 0xf0) | (value >> 8 & 0x0f));
	}
}

/* The 360 KB floppy with a subdirectory added by hand: SUB at cluster 33 holding INNER.TXT at 34 and a deleted
   entry. */
static bool floppy_with_subdirectory(dd_test* t, dd_arena* scratch)
{
	report_copy report;
	dd_error error;
	if (!DD_EXPECT_OK(t, build_floppy(t, scratch, 360, sample_files(), "test disk", &report, &error)))
	{
		return false;
	}
	uint8_t* sub = floppy_storage + 5 * DOS_DISK_SECTOR_SIZE + 6 * 32;
	memcpy(sub, "SUB        ", 11);
	sub[11] = 0x10;
	sub[26] = 33;
	uint8_t* listing = floppy_storage + cluster_at(33);
	memcpy(listing, ".          ", 11);
	listing[11] = 0x10;
	listing[26] = 33;
	memcpy(listing + 32, "..         ", 11);
	listing[43] = 0x10;
	static const uint8_t deleted[11] = {0xe5, 'D', 'E', 'L', 'E', 'T', 'E', 'D', 'T', 'X', 'T'};
	memcpy(listing + 64, deleted, sizeof deleted);
	memcpy(listing + 96, "INNER   TXT", 11);
	listing[96 + 11] = 0x20;
	listing[96 + 26] = 34;
	listing[96 + 28] = 5;
	memcpy(floppy_storage + cluster_at(34), "hello", 5);
	set_fat12(33, 0xfff);
	set_fat12(34, 0xfff);
	return true;
}

static void test_floppy_read(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!floppy_with_subdirectory(t, &scratch))
	{
		dd_arena_free(&scratch);
		return;
	}
	const dos_view_disk_file files = sample_files();
	const dos_disk_stamp stamp = sample_stamp();
	dd_view_file view = {dd_view_u8_make(floppy_storage, FLOPPY_360)};
	const dd_file_reader image = dd_view_file_reader(&view);
	dd_error error;
	memset(&error, 0, sizeof error);

	volumes_copy volumes;
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error));
	if (!DD_EXPECT_EQ_U64(t, 1, volumes.count)) /* a floppy is one volume */
	{
		dd_arena_free(&scratch);
		return;
	}
	const dos_disk_volume* volume = &volumes.v[0].volume;
	DD_EXPECT_EQ_U64(t, 'A', volume->drive); /* a floppy is A: */
	/* Its volume, label and free space are found. */
	DD_EXPECT(t, volume->formatted && !volume->fat16 && volume->type == 0 && label_is(&volumes, 0, "TEST DISK") &&
	                 volume->clusters == 354 && volume->free_clusters == 354 - 33);

	listing_copy entries;
	DD_EXPECT_OK(t, list_entries(t, &scratch, &image, volume, &entries, &error));
	/* The listing names every file and directory, and no label or deleted entry. */
	uint8_t paths[512];
	DD_EXPECT_STR(t, "\\IO.SYS \\MSDOS.SYS \\COMMAND.COM \\EMPTY.TXT \\README.LON \\SUB/ \\SUB\\INNER.TXT ",
	              listing_paths(&entries, dd_slice_u8_make(paths, sizeof paths)));
	/* An entry's size and date are listed. */
	DD_EXPECT(t, entries.count > 2 && entries.e[2].size == 25000 && entries.e[2].date == stamp.date &&
	                 entries.e[2].time == stamp.time);

	dd_view_u8 data;
	DD_EXPECT_OK(t, read_file(&scratch, &image, volume, "\\command.com", &data, &error)); /* read back whole */
	DD_EXPECT_BYTES(t, files.p[2].data, data);
	DD_EXPECT_OK(t, read_file(&scratch, &image, volume, "sub/inner.txt", &data, &error)); /* from a subdirectory */
	DD_EXPECT_BYTES(t, dd_string_bytes(dos_test_str("hello")), data);
	DD_EXPECT_OK(t, read_file(&scratch, &image, volume, "EMPTY.TXT", &data, &error)); /* an empty file is nothing */
	DD_EXPECT_EQ_U64(t, 0, data.len);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, read_file(&scratch, &image, volume, "\\deleted.txt", &data, &error));
	/* A directory is not read as a file. */
	DD_EXPECT_STATUS(t, DD_IS_DIRECTORY, read_file(&scratch, &image, volume, "\\sub", &data, &error));
	DD_EXPECT(t, error_says(&error, "directory"));
	DD_EXPECT_STATUS(t, DD_NOT_DIRECTORY, read_file(&scratch, &image, volume, "\\command.com\\x", &data, &error));

	/* A name that really starts with E5h is stored as 05h: it lists with its E5h, and that path reads it. */
	floppy_storage[cluster_at(33) + 96] = 0x05;
	DD_EXPECT_OK(t, list_entries(t, &scratch, &image, volume, &entries, &error));
	DD_EXPECT(t, lists(&entries, "\\SUB\\\xe5NNER.TXT"));
	DD_EXPECT_OK(t, read_file(&scratch, &image, volume, "\\sub\\\xe5nner.txt", &data, &error));
	DD_EXPECT_BYTES(t, dd_string_bytes(dos_test_str("hello")), data);
	DD_EXPECT_STATUS(t, DD_NOT_FOUND, read_file(&scratch, &image, volume, "\\sub\\inner.txt", &data, &error));
	dd_arena_free(&scratch);
}

/* A damaged image: a second entry for SUB is listed but SUB is walked once, and a directory whose clusters loop is an
   error, not an endless read. */
static void test_floppy_damaged(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!floppy_with_subdirectory(t, &scratch))
	{
		dd_arena_free(&scratch);
		return;
	}
	dd_view_file view = {dd_view_u8_make(floppy_storage, FLOPPY_360)};
	const dd_file_reader image = dd_view_file_reader(&view);
	dd_error error;
	memset(&error, 0, sizeof error);
	volumes_copy volumes;
	if (!DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error)) || !DD_EXPECT(t, volumes.count == 1))
	{
		dd_arena_free(&scratch);
		return;
	}
	const dos_disk_volume* volume = &volumes.v[0].volume;

	uint8_t* sub = floppy_storage + 5 * DOS_DISK_SECTOR_SIZE + 6 * 32;
	uint8_t* twin = floppy_storage + 5 * DOS_DISK_SECTOR_SIZE + 7 * 32;
	memcpy(twin, sub, 32);
	memcpy(twin, "TWIN       ", 11);
	listing_copy entries;
	DD_EXPECT_OK(t, list_entries(t, &scratch, &image, volume, &entries, &error));
	DD_EXPECT(t, entries.count == 8 && strcmp(entries.e[7].path, "\\TWIN") == 0);

	set_fat12(33, 33);
	DD_EXPECT_STATUS(t, DD_MALFORMED, list_entries(t, &scratch, &image, volume, &entries, &error));
	DD_EXPECT(t, error_says(&error, "broken"));
	dd_view_u8 data;
	DD_EXPECT(t, read_file(&scratch, &image, volume, "sub/inner.txt", &data, &error) != DD_OK); /* nor read through */
	dd_arena_free(&scratch);
}

static void put_le16(size_t at, uint16_t value)
{
	floppy_storage[at] = (uint8_t)value;
	floppy_storage[at + 1] = (uint8_t)(value >> 8);
}

static void put_le32(size_t at, uint32_t value)
{
	put_le16(at, (uint16_t)value);
	put_le16(at + 2, (uint16_t)(value >> 16));
}

/* The floppy in floppy_storage, cut to its first size bytes, as a reader. */
static dd_file_reader cut_floppy(dd_view_file* view, size_t size)
{
	view->bytes = dd_view_u8_make(floppy_storage, size);
	return dd_view_file_reader(view);
}

/* A floppy cut short and one whose structures say more than they hold: each is read through a reader that stops at
   its end, so what is cut or claims too much is an error, or the end of what is read - never a read past the image. */
static void test_floppy_cut(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	report_copy report;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, build_floppy(t, &scratch, 360, sample_files(), "test disk", &report, &error)))
	{
		dd_arena_free(&scratch);
		return;
	}
	const size_t root = 5 * DOS_DISK_SECTOR_SIZE;
	const size_t command = root + 3 * 32; /* COMMAND.COM's entry, after IO.SYS, MSDOS.SYS and the label */
	dd_view_file view;
	volumes_copy volumes;
	listing_copy entries;
	dd_view_u8 data;

	/* Shorter than a sector, there is nothing to read. */
	dd_file_reader image = cut_floppy(&view, 100);
	DD_EXPECT(t, read_volumes(t, &scratch, &image, &volumes, &error) != DD_OK);
	DD_EXPECT(t, error_says(&error, "first sector"));

	/* Cut in the FAT, the volume is there but not readable, and listing it says why. */
	image = cut_floppy(&view, DOS_DISK_SECTOR_SIZE + 100);
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error));
	if (DD_EXPECT(t, volumes.count == 1 && !volumes.v[0].volume.formatted))
	{
		DD_EXPECT(t, list_entries(t, &scratch, &image, &volumes.v[0].volume, &entries, &error) != DD_OK);
		DD_EXPECT(t, error_says(&error, "FAT"));
	}

	/* Cut in the root directory. */
	image = cut_floppy(&view, root + 100);
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error));
	if (DD_EXPECT(t, volumes.count == 1 && !volumes.v[0].volume.formatted))
	{
		DD_EXPECT(t, list_entries(t, &scratch, &image, &volumes.v[0].volume, &entries, &error) != DD_OK);
		DD_EXPECT(t, error_says(&error, "root directory"));
	}

	/* Cut in COMMAND.COM's clusters, 7 to 31, at the first sector of cluster 16: it is listed, and reading it says which
	   cluster could not be read. */
	image = cut_floppy(&view, 40 * DOS_DISK_SECTOR_SIZE);
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error));
	if (DD_EXPECT(t, volumes.count == 1 && volumes.v[0].volume.formatted))
	{
		DD_EXPECT_OK(t, list_entries(t, &scratch, &image, &volumes.v[0].volume, &entries, &error));
		DD_EXPECT(t, lists(&entries, "\\COMMAND.COM"));
		DD_EXPECT(t, read_file(&scratch, &image, &volumes.v[0].volume, "\\COMMAND.COM", &data, &error) != DD_OK);
		DD_EXPECT(t, error_says(&error, "cluster 16"));
	}

	/* A boot sector that claims 744 clusters, more than its two sectors of FAT have entries for: those past the FAT,
	   from 682 on, read as the end of a chain rather than as what follows it, so they are not free. Of the 680 the FAT
	   holds, the files take 31. */
	image = cut_floppy(&view, FLOPPY_360);
	put_le16(19, 1500);
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error));
	DD_EXPECT(t, volumes.count == 1 && volumes.v[0].volume.formatted && volumes.v[0].volume.clusters == 744 &&
	                 volumes.v[0].volume.free_clusters == 680 - 31);
	put_le16(19, 720);

	/* A file that claims more than its clusters hold is cut short where its chain ends. */
	put_le32(command + 28, 40000);
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error));
	if (DD_EXPECT_EQ_U64(t, 1, volumes.count))
	{
		DD_EXPECT_STATUS(t, DD_TRUNCATED,
		                 read_file(&scratch, &image, &volumes.v[0].volume, "\\COMMAND.COM", &data, &error));
		DD_EXPECT(t, error_says(&error, "shorter"));
	}
	put_le32(command + 28, 25000);

	/* A root directory full to its last entry, with no end marker, ends where its bytes do. */
	for (size_t i = 0; i < 112; ++i)
	{
		char name[12];
		(void)snprintf(name, sizeof name, "F%03zu    TXT", i);
		memset(floppy_storage + root + i * 32, 0, 32);
		memcpy(floppy_storage + root + i * 32, name, 11);
		floppy_storage[root + i * 32 + 11] = 0x20;
	}
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error));
	if (DD_EXPECT_EQ_U64(t, 1, volumes.count))
	{
		DD_EXPECT_OK(t, list_entries(t, &scratch, &image, &volumes.v[0].volume, &entries, &error));
		DD_EXPECT_EQ_U64(t, 112, entries.count);
	}
	dd_arena_free(&scratch);
}

/* A directory entry whose cluster is past the volume: it is listed, but neither walked nor read through. */
static void test_floppy_cluster_out(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	if (!floppy_with_subdirectory(t, &scratch))
	{
		dd_arena_free(&scratch);
		return;
	}
	put_le16(5 * DOS_DISK_SECTOR_SIZE + 6 * 32 + 26, 400); /* SUB, at cluster 400 of 354 */
	dd_view_file view;
	const dd_file_reader image = cut_floppy(&view, FLOPPY_360);
	dd_error error;
	memset(&error, 0, sizeof error);
	volumes_copy volumes;
	listing_copy entries;
	dd_view_u8 data;
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &image, &volumes, &error));
	if (DD_EXPECT_EQ_U64(t, 1, volumes.count))
	{
		DD_EXPECT_OK(t, list_entries(t, &scratch, &image, &volumes.v[0].volume, &entries, &error));
		DD_EXPECT(t, entries.count == 6 && lists(&entries, "\\SUB") && !lists(&entries, "\\SUB\\INNER.TXT"));
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 read_file(&scratch, &image, &volumes.v[0].volume, "sub\\inner.txt", &data, &error));
		DD_EXPECT(t, error_says(&error, "broken"));
	}
	dd_arena_free(&scratch);
}

/* A 360 KB floppy's root directory holds 112 entries, and a file bigger than the floppy does not fit. */
static void test_floppy_limits(dd_test* t)
{
	static dos_disk_file many[120];
	static char names[120][8];
	static const uint8_t one = 1;
	static uint8_t big[400000];
	for (size_t i = 0; i < sizeof many / sizeof many[0]; ++i)
	{
		(void)snprintf(names[i], sizeof names[i], "f%zu", i);
		many[i].name = dd_string_cstr(names[i]);
		many[i].data = dd_view_u8_make(&one, 1);
		many[i].system = false;
	}
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	report_copy report;
	dd_error error;
	memset(&error, 0, sizeof error);
	dos_view_disk_file files = {many, sizeof many / sizeof many[0]};
	DD_EXPECT_STATUS(t, DD_LIMIT, build_floppy(t, &scratch, 360, files, "", &report, &error));
	DD_EXPECT(t, error_says(&error, "root directory"));

	dos_disk_file huge;
	huge.name = dos_test_str("big");
	huge.data = dd_view_of(big, sizeof big);
	huge.system = false;
	files.p = &huge;
	files.len = 1;
	DD_EXPECT_STATUS(t, DD_LIMIT, build_floppy(t, &scratch, 360, files, "", &report, &error));
	DD_EXPECT(t, error_says(&error, "full"));

	/* Another size, a short boot sector, and an image smaller than the floppy are refused. */
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, build_floppy(t, &scratch, 720, no_files(), "", &report, &error));
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dos_disk_report* result = NULL;
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 dos_disk_build_floppy(360, dd_view_u8_make(boot, 100), no_files(), dos_test_str(""),
	                                       sample_stamp(), &scratch, dd_slice_u8_make(floppy_storage, FLOPPY_360),
	                                       &pack, &result, &error));
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 dos_disk_build_floppy(360, dd_view_of(boot, sizeof boot), no_files(), dos_test_str(""),
	                                       sample_stamp(), &scratch, dd_slice_u8_make(floppy_storage, FLOPPY_360 - 1),
	                                       &pack, &result, &error));
	DD_EXPECT(t, result == NULL);
	dd_arena_free(&scratch);
}

/* ---- Hard disks ---------------------------------------------------------------------------------------------- */

static void sector_of(const dos_test_sectors* image, uint64_t number, uint8_t out[DOS_DISK_SECTOR_SIZE])
{
	dos_test_sectors_read(image, number, dd_slice_u8_make(out, DOS_DISK_SECTOR_SIZE));
}

/* A 20 MB disk with 5 MB partitions: C: and three logical drives, all FAT12, on 16 heads and 63 sectors a track. */
static void test_hard_disk(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dos_test_sectors image;
	dos_test_sectors_init(&image, t->alloc);
	const dd_file_reader reader = dos_test_sectors_reader(&image);
	const dos_view_disk_file files = sample_files();
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	dos_disk_layout layout;
	memset(&layout, 0, sizeof layout);
	layout.megabytes = 20;
	layout.partition_megabytes = 5;
	report_copy report;
	dd_error error;
	memset(&error, 0, sizeof error);
	DD_EXPECT_OK(t, build_hard_disk(t, &scratch, &layout, dd_view_of(master, sizeof master), files, "dos4z", &image,
	                                &report, &error));
	/* Whole cylinders. */
	DD_EXPECT(t, report.cylinders == 40 && report.heads == 16 && report.sectors_per_track == 63 &&
	                 report.sectors == 40320);
	/* C: is a cylinder-aligned FAT12 partition. */
	const dos_disk_volume* c = &report.volumes.v[0].volume;
	DD_EXPECT(t, report.volumes.count == 4 && c->start == 63 && c->sectors == 10017 && c->type == 0x01 &&
	                 c->sectors_per_cluster == 8);

	uint8_t sector[DOS_DISK_SECTOR_SIZE];
	sector_of(&image, 0, sector);
	const dd_view_u8 s = dd_view_of(sector, sizeof sector);
	DD_EXPECT(t, sector[0] == 0xfa && sector[510] == 0x55); /* the master boot record keeps its code */
	/* C: is active, at head 1 of cylinder 0. */
	DD_EXPECT(t, sector[0x1be] == 0x80 && sector[0x1bf] == 1 && sector[0x1c0] == 1 && sector[0x1c1] == 0 &&
	                 sector[0x1c2] == 0x01 && le32_at(s, 0x1c6) == 63 && le32_at(s, 0x1ca) == 10017);
	/* The extended partition holds the rest of the disk. */
	DD_EXPECT(t, sector[0x1d2] == 0x05 && le32_at(s, 0x1d6) == 10080 && le32_at(s, 0x1da) == 30240);
	/* D:'s EBR places D: and links the next EBR, relative to the extended partition. */
	sector_of(&image, 10080, sector);
	DD_EXPECT(t, sector[0x1c2] == 0x01 && le32_at(s, 0x1c6) == 63 && le32_at(s, 0x1ca) == 10017 &&
	                 sector[0x1d2] == 0x05 && le32_at(s, 0x1d6) == 10080 && le32_at(s, 0x1da) == 10080);
	sector_of(&image, 30240, sector);
	DD_EXPECT_EQ_U64(t, 0, sector[0x1d2]); /* the last EBR links nothing */
	/* C:'s boot sector counts the sectors before it and is drive 80h. */
	sector_of(&image, 63, sector);
	DD_EXPECT(t, le32_at(s, 28) == 63 && sector[36] == 0x80 && le32_at(s, 39) == 0x12345678 + 63 &&
	                 sector[21] == 0xf8 && memcmp(sector + 43, "DOS4Z      FAT12   ", 19) == 0);

	volumes_copy volumes;
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT_EQ_U64(t, 4, volumes.count); /* the reader finds all four */
	/* The logical drives follow the EBR chain in order. */
	DD_EXPECT(t, label_is(&volumes, 0, "DOS4Z") && label_is(&volumes, 1, "DRIVE D") &&
	                 label_is(&volumes, 3, "DRIVE F") && volumes.v[3].volume.start == 30303 &&
	                 volumes.v[3].volume.type == 0x01);
	dd_view_u8 data;
	DD_EXPECT_OK(t, read_file(&scratch, &reader, &volumes.v[0].volume, "\\IO.SYS", &data, &error)); /* C: holds it */
	DD_EXPECT_BYTES(t, files.p[0].data, data);
	listing_copy entries;
	DD_EXPECT_OK(t, list_entries(t, &scratch, &reader, &volumes.v[2].volume, &entries, &error));
	DD_EXPECT_EQ_U64(t, 0, entries.count); /* a logical drive is empty */
	/* The volumes are C: to F:. */
	DD_EXPECT(t, volumes.v[0].volume.drive == 'C' && volumes.v[3].volume.drive == 'F' &&
	                 report.volumes.v[3].volume.drive == 'F');

	/* DOS letters each partition of a DOS type, formatted or not, and no other: with C:'s made Linux's and E:'s boot
	   sector wiped, D: is C: and E: is an unformatted D:. */
	sector_of(&image, 0, sector);
	sector[0x1c2] = 0x83;
	DD_EXPECT_OK(t, dos_test_sectors_write(&image, 0, dd_view_of(sector, sizeof sector)));
	static const uint8_t blank[DOS_DISK_SECTOR_SIZE] = {0};
	DD_EXPECT_OK(t, dos_test_sectors_write(&image, volumes.v[2].volume.start * DOS_DISK_SECTOR_SIZE,
	                                       dd_view_of(blank, sizeof blank)));
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT(t, volumes.count == 4 && volumes.v[0].volume.drive == 0 && volumes.v[1].volume.drive == 'C' &&
	                 !volumes.v[2].volume.formatted && volumes.v[2].volume.drive == 'D' &&
	                 volumes.v[3].volume.drive == 'E');

	/* An EBR that links back to itself ends the chain rather than giving the same volume another letter. */
	sector_of(&image, 10080 + 10080, sector);
	memset(sector + 0x1d6, 0, 4);
	DD_EXPECT_OK(t, dos_test_sectors_write(&image, (uint64_t)(10080 + 10080) * DOS_DISK_SECTOR_SIZE,
	                                       dd_view_of(sector, sizeof sector)));
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT_EQ_U64(t, 3, volumes.count);
	dos_test_sectors_free(&image);
	dd_arena_free(&scratch);
}

static void test_hard_disk_tables(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dos_test_sectors image;
	dos_test_sectors_init(&image, t->alloc);
	const dd_file_reader reader = dos_test_sectors_reader(&image);
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	const dd_view_u8 mbr = dd_view_of(master, sizeof master);
	report_copy report;
	volumes_copy volumes;
	dd_error error;
	memset(&error, 0, sizeof error);
	dos_disk_layout layout;
	memset(&layout, 0, sizeof layout);

	/* What is left in master_boot's partition table slots is cleared rather than turning into phantom partitions. */
	uint8_t dirty[DOS_DISK_SECTOR_SIZE];
	memset(dirty, 0x20, sizeof dirty);
	dirty[0] = 0xfa;
	dirty[510] = 0x55;
	dirty[511] = 0xaa;
	layout.megabytes = 20;
	layout.partition_megabytes = 20;
	DD_EXPECT_OK(t, build_hard_disk(t, &scratch, &layout, dd_view_of(dirty, sizeof dirty), no_files(), "CLEAN", &image,
	                                &report, &error));
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT(t, volumes.count == 1 && volumes.v[0].volume.drive == 'C');

	/* Heads above 255 are refused, and so is a master boot record that is not a sector. */
	layout.heads = 300;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 build_hard_disk(t, &scratch, &layout, mbr, no_files(), "", &image, &report, &error));
	layout.heads = 0;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 build_hard_disk(t, &scratch, &layout, dd_view_u8_make(master, 64), no_files(), "", &image, &report,
	                                 &error));

	/* FAT16 partition types: 04h up to 32 MB, 06h beyond, 0Eh and 0Fh with LBA - and a small one is still 01h. */
	layout.megabytes = 40;
	layout.partition_megabytes = 20;
	layout.lba_types = true;
	DD_EXPECT_OK(t, build_hard_disk(t, &scratch, &layout, mbr, no_files(), "", &image, &report, &error));
	const volumes_copy* v = &report.volumes;
	DD_EXPECT(t, v->count == 3 && v->v[0].volume.type == 0x0e && v->v[1].volume.type == 0x0e &&
	                 v->v[2].volume.type == 0x01 && v->v[0].volume.sectors_per_cluster == 4 && v->v[0].volume.fat16);
	uint8_t sector[DOS_DISK_SECTOR_SIZE];
	sector_of(&image, 0, sector);
	DD_EXPECT_EQ_U64(t, 0x0f, sector[0x1d2]); /* the extended partition is 0Fh with LBA */
	/* The reader tells FAT16 from FAT12 by the cluster count. */
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT(t, volumes.count == 3 && volumes.v[0].volume.fat16 && !volumes.v[2].volume.fat16);
	layout.lba_types = false;
	DD_EXPECT_OK(t, build_hard_disk(t, &scratch, &layout, mbr, no_files(), "", &image, &report, &error));
	DD_EXPECT_EQ_U64(t, 0x04, report.volumes.v[0].volume.type); /* FAT16 under 32 MB */
	layout.megabytes = 64;
	layout.partition_megabytes = 64;
	DD_EXPECT_OK(t, build_hard_disk(t, &scratch, &layout, mbr, no_files(), "", &image, &report, &error));
	DD_EXPECT(t, report.volumes.count == 1 && report.volumes.v[0].volume.type == 0x06 &&
	                 report.volumes.v[0].volume.sectors == 130977); /* over 32 MB */
	dos_test_sectors_free(&image);
	dd_arena_free(&scratch);
}

/* Writes a little-endian double word into sector number of the image. */
static void patch_sector(dd_test* t, dos_test_sectors* image, uint64_t number, size_t at, uint32_t value)
{
	uint8_t sector[DOS_DISK_SECTOR_SIZE];
	sector_of(image, number, sector);
	for (size_t i = 0; i < 4; ++i)
	{
		sector[at + i] = (uint8_t)(value >> (8 * i));
	}
	DD_EXPECT_OK(t, dos_test_sectors_write(image, number * DOS_DISK_SECTOR_SIZE, dd_view_of(sector, sizeof sector)));
}

/* Partition tables that are not tables, or that point past the image: a first sector that is neither a boot sector nor
   a partition table is an error; a volume past the image is listed with nothing readable on it; and an extended
   partition or a link past it is broken. */
static void test_hard_disk_damaged(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dos_test_sectors image;
	dos_test_sectors_init(&image, t->alloc);
	const dd_file_reader reader = dos_test_sectors_reader(&image);
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	dos_disk_layout layout;
	memset(&layout, 0, sizeof layout);
	layout.megabytes = 20;
	layout.partition_megabytes = 5;
	report_copy report;
	volumes_copy volumes;
	listing_copy entries;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, build_hard_disk(t, &scratch, &layout, dd_view_of(master, sizeof master), no_files(), "",
	                                     &image, &report, &error)))
	{
		dos_test_sectors_free(&image);
		dd_arena_free(&scratch);
		return;
	}
	const uint32_t far_away = 0x7fffff00; /* a sector well past the 40320 of the image */

	/* No signature: the master boot record's code is no boot sector, and without 55h AAh it is no partition table. */
	uint8_t sector[DOS_DISK_SECTOR_SIZE];
	sector_of(&image, 0, sector);
	sector[510] = 0;
	DD_EXPECT_OK(t, dos_test_sectors_write(&image, 0, dd_view_of(sector, sizeof sector)));
	DD_EXPECT_STATUS(t, DD_MALFORMED, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT(t, error_says(&error, "neither a boot sector nor a partition table"));
	sector[510] = 0x55;
	DD_EXPECT_OK(t, dos_test_sectors_write(&image, 0, dd_view_of(sector, sizeof sector)));

	/* C: past the image is still C:, unformatted, and listing it says its boot sector cannot be read. */
	patch_sector(t, &image, 0, 0x1c6, far_away);
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	if (DD_EXPECT(t, volumes.count == 4 && volumes.v[0].volume.start == far_away && !volumes.v[0].volume.formatted &&
	                     volumes.v[0].volume.drive == 'C'))
	{
		DD_EXPECT(t, list_entries(t, &scratch, &reader, &volumes.v[0].volume, &entries, &error) != DD_OK);
		DD_EXPECT(t, error_says(&error, "boot sector"));
	}
	patch_sector(t, &image, 0, 0x1c6, 63);

	/* So is a logical drive past it. */
	patch_sector(t, &image, 10080, 0x1c6, far_away);
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT(t, volumes.count == 4 && volumes.v[1].volume.start == (uint64_t)10080 + far_away &&
	                 !volumes.v[1].volume.formatted && volumes.v[2].volume.formatted);
	patch_sector(t, &image, 10080, 0x1c6, 63);

	/* An extended partition past the image, and a link to an EBR past it, are broken. */
	patch_sector(t, &image, 0, 0x1d6, far_away);
	DD_EXPECT_STATUS(t, DD_MALFORMED, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT(t, error_says(&error, "broken extended partition"));
	patch_sector(t, &image, 0, 0x1d6, 10080);
	patch_sector(t, &image, 10080, 0x1d6, far_away);
	DD_EXPECT_STATUS(t, DD_MALFORMED, read_volumes(t, &scratch, &reader, &volumes, &error));
	patch_sector(t, &image, 10080, 0x1d6, 10080);
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT_EQ_U64(t, 4, volumes.count); /* put back, the disk reads as it did */

	/* A parameter block that claims more sectors than C:'s partition holds: the clusters past the partition are not
	   C:'s, so it counts no more of them and lists as it did. */
	const uint32_t clusters = volumes.v[0].volume.clusters;
	sector_of(&image, 63, sector);
	uint8_t original[DOS_DISK_SECTOR_SIZE];
	memcpy(original, sector, sizeof sector);
	const uint32_t total = sector[0x13] != 0 || sector[0x14] != 0
	                           ? (uint32_t)(sector[0x13] | sector[0x14] << 8)
	                           : (uint32_t)(sector[0x20] | sector[0x21] << 8 | sector[0x22] << 16 | sector[0x23] << 24);
	const uint32_t claimed = total + 2000;
	sector[0x13] = 0;
	sector[0x14] = 0;
	for (size_t i = 0; i < 4; ++i)
	{
		sector[0x20 + i] = (uint8_t)(claimed >> (8 * i));
	}
	DD_EXPECT_OK(t, dos_test_sectors_write(&image, 63 * DOS_DISK_SECTOR_SIZE, dd_view_of(sector, sizeof sector)));
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	if (DD_EXPECT(t, volumes.count == 4 && volumes.v[0].volume.formatted))
	{
		DD_EXPECT_EQ_U64(t, clusters, volumes.v[0].volume.clusters);
		DD_EXPECT_OK(t, list_entries(t, &scratch, &reader, &volumes.v[0].volume, &entries, &error));
	}
	DD_EXPECT_OK(t, dos_test_sectors_write(&image, 63 * DOS_DISK_SECTOR_SIZE, dd_view_of(original, sizeof original)));

	/* Cut after its master boot record, C: has nothing readable and the extended partition's EBR is not there. */
	image.length = DOS_DISK_SECTOR_SIZE;
	DD_EXPECT_STATUS(t, DD_MALFORMED, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT(t, error_says(&error, "broken extended partition"));
	dos_test_sectors_free(&image);
	dd_arena_free(&scratch);
}

/* 8.5 GB: 255 heads, and partitions past cylinder 1023 get the largest CHS address. */
static void test_large_disk(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dos_test_sectors image;
	dos_test_sectors_init(&image, t->alloc);
	const dd_file_reader reader = dos_test_sectors_reader(&image);
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	const dd_view_u8 mbr = dd_view_of(master, sizeof master);
	report_copy report;
	volumes_copy volumes;
	dd_error error;
	memset(&error, 0, sizeof error);
	dos_disk_layout layout;
	memset(&layout, 0, sizeof layout);
	layout.megabytes = 8500;
	layout.partition_megabytes = 2047;
	layout.lba_types = true;
	DD_EXPECT_OK(t, build_hard_disk(t, &scratch, &layout, mbr, no_files(), "", &image, &report, &error));
	/* Five volumes, the first with 32 KB clusters. */
	const volumes_copy* v = &report.volumes;
	DD_EXPECT(t, report.heads == 255 && report.cylinders == 1083 && v->count == 5 &&
	                 v->v[0].volume.sectors_per_cluster == 64 && v->v[4].volume.sectors_per_cluster == 16);
	if (v->count == 5)
	{
		uint8_t sector[DOS_DISK_SECTOR_SIZE];
		sector_of(&image, v->v[4].volume.start - 63, sector);
		DD_EXPECT(t, sector[0x1bf] == 0xfe && sector[0x1c0] == 0xff && sector[0x1c1] == 0xff);
	}
	/* The reader follows the chain past cylinder 1023. */
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &reader, &volumes, &error));
	DD_EXPECT(t, volumes.count == 5 && label_is(&volumes, 4, "DRIVE G"));

	/* A disk under two cylinders is refused. */
	layout.megabytes = 15;
	layout.heads = 255;
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 build_hard_disk(t, &scratch, &layout, mbr, no_files(), "", &image, &report, &error));
	dos_test_sectors_free(&image);
	dd_arena_free(&scratch);
}

/* ---- Packed results ------------------------------------------------------------------------------------------ */

/* A block's bytes copied into storage, which is aligned to 8, and checked there as a block of its kind. */
static const dd_block* copy_block(const dd_block* block, dd_slice_u8 storage, uint32_t magic, uint32_t version)
{
	if (block->size > storage.len)
	{
		return NULL;
	}
	memcpy(storage.p, block, block->size);
	return dd_block_check(dd_view_u8_make(storage.p, block->size), magic, version);
}

/* A build's report: into the caller's buffer, refused as too small with the size it needs, from the allocator, and
   copied. */
static void test_report_results(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	const dd_view_u8 boot_view = dd_view_of(boot, sizeof boot);
	const dd_slice_u8 floppy = dd_slice_u8_make(floppy_storage, FLOPPY_360);
	const dd_string label = dos_test_str("test disk");
	dd_error error;
	memset(&error, 0, sizeof error);

	/* Too small, with no allocator: DD_TOO_SMALL, the size it needs, and nothing written. */
	const uint64_t fill = UINT64_C(0x5555555555555555);
	uint64_t small[2] = {fill, fill};
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
	const dos_disk_report* report = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 dos_disk_build_floppy(360, boot_view, sample_files(), label, sample_stamp(), &scratch, floppy,
	                                       &pack, &report, &error));
	DD_EXPECT(t, report == NULL && pack.needed > sizeof small && !pack.allocated);
	DD_EXPECT(t, small[0] == fill && small[1] == fill);
	const size_t needed = pack.needed;

	/* Into a buffer that holds it. */
	static uint64_t buffer[64];
	if (!DD_EXPECT(t, needed <= sizeof buffer))
	{
		dd_arena_free(&scratch);
		return;
	}
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)buffer, sizeof buffer));
	DD_EXPECT_OK(t, dos_disk_build_floppy(360, boot_view, sample_files(), label, sample_stamp(), &scratch, floppy,
	                                      &pack, &report, &error));
	DD_EXPECT(t, report != NULL && (const void*)report == (const void*)buffer && !pack.allocated);
	DD_EXPECT_EQ_U64(t, needed, pack.needed);
	if (report != NULL)
	{
		DD_EXPECT_EQ_U64(t, needed, report->block.size);
		DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)buffer, needed), DOS_DISK_REPORT_MAGIC,
		                            DOS_DISK_REPORT_VERSION) == &report->block);
		const dos_disk_volume_list volumes = dos_disk_report_volumes(report);
		DD_EXPECT(t, volumes.len == 1 && volumes.p[0].drive == 'A');
		DD_EXPECT_STR(t, "TEST DISK", dos_disk_volume_label(&report->block, &volumes.p[0]));
	}

	/* From the allocator, when the buffer is too small, given back with dd_block_free. */
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
	pack.alloc = t->alloc;
	pack.tag = 7;
	report = NULL;
	DD_EXPECT_OK(t, dos_disk_build_floppy(360, boot_view, sample_files(), label, sample_stamp(), &scratch, floppy,
	                                      &pack, &report, &error));
	DD_EXPECT(t, report != NULL && pack.allocated && pack.needed == needed);
	if (report != NULL)
	{
		DD_EXPECT_EQ_U64(t, 7, report->block.tag);
		DD_EXPECT_EQ_U64(t, DOS_DISK_REPORT_MAGIC, report->block.magic);

		/* A copy is a block of its own, read through the same accessors. */
		static uint64_t copy[64];
		const dd_block* copied = copy_block(&report->block, dd_slice_u8_make((uint8_t*)copy, sizeof copy),
		                                    DOS_DISK_REPORT_MAGIC, DOS_DISK_REPORT_VERSION);
		DD_EXPECT(t, copied != NULL);
		dd_block_free(&report->block, t->alloc);
		if (copied != NULL)
		{
			const dos_disk_report* again = (const dos_disk_report*)(const void*)copied;
			const dos_disk_volume_list volumes = dos_disk_report_volumes(again);
			DD_EXPECT(t, again->sectors == 720 && again->heads == 2 && volumes.len == 1);
			if (volumes.len == 1)
			{
				DD_EXPECT_STR(t, "TEST DISK", dos_disk_volume_label(copied, &volumes.p[0]));
			}
			/* A block of another kind, or cut short, is none. */
			DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy, copied->size), DOS_DISK_LISTING_MAGIC,
			                            DOS_DISK_LISTING_VERSION) == NULL);
			DD_EXPECT(t, dd_block_check(dd_view_u8_make((const uint8_t*)copy, copied->size - 8), DOS_DISK_REPORT_MAGIC,
			                            DOS_DISK_REPORT_VERSION) == NULL);
		}
	}
	dd_arena_free(&scratch);
}

/* The list of volumes and a listing, each into a buffer, refused as too small, from the allocator and copied; and a
   file's bytes refused as too small with the size it needs. */
static void test_read_results(dd_test* t)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	report_copy report;
	dd_error error;
	memset(&error, 0, sizeof error);
	if (!DD_EXPECT_OK(t, build_floppy(t, &scratch, 360, sample_files(), "test disk", &report, &error)))
	{
		dd_arena_free(&scratch);
		return;
	}
	dd_view_file view = {dd_view_u8_make(floppy_storage, FLOPPY_360)};
	const dd_file_reader image = dd_view_file_reader(&view);

	/* The volumes. */
	static uint64_t buffer[512];
	uint64_t small[2] = {0, 0};
	dd_pack pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
	const dos_disk_volumes* volumes = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, dos_disk_read_volumes(&image, &scratch, &pack, &volumes, &error));
	DD_EXPECT(t, volumes == NULL && pack.needed > sizeof small);
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)buffer, sizeof buffer));
	DD_EXPECT_OK(t, dos_disk_read_volumes(&image, &scratch, &pack, &volumes, &error));
	DD_EXPECT(t, volumes != NULL && (const void*)volumes == (const void*)buffer && !pack.allocated);
	if (volumes == NULL)
	{
		dd_arena_free(&scratch);
		return;
	}
	const dos_disk_volume_list list = dos_disk_volumes_list(volumes);
	DD_EXPECT(t, list.len == 1 && dd_block_check(dd_view_u8_make((const uint8_t*)buffer, pack.needed),
	                                             DOS_DISK_VOLUMES_MAGIC, DOS_DISK_VOLUMES_VERSION) == &volumes->block);
	if (list.len != 1)
	{
		dd_arena_free(&scratch);
		return;
	}
	const dos_disk_volume volume = list.p[0];

	/* The listing: refused, then allocated, then copied. */
	pack = dd_pack_into(dd_slice_u8_make((uint8_t*)small, sizeof small));
	const dos_disk_listing* listing = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, dos_disk_list(&image, &volume, &scratch, &pack, &listing, &error));
	DD_EXPECT(t, listing == NULL && pack.needed > sizeof small);
	pack = dd_pack_alloc(t->alloc);
	DD_EXPECT_OK(t, dos_disk_list(&image, &volume, &scratch, &pack, &listing, &error));
	DD_EXPECT(t, listing != NULL && pack.allocated);
	if (listing != NULL)
	{
		static uint64_t copy[512];
		const dd_block* copied = copy_block(&listing->block, dd_slice_u8_make((uint8_t*)copy, sizeof copy),
		                                    DOS_DISK_LISTING_MAGIC, DOS_DISK_LISTING_VERSION);
		dd_block_free(&listing->block, t->alloc);
		DD_EXPECT(t, copied != NULL);
		if (copied != NULL)
		{
			const dos_disk_listing* again = (const dos_disk_listing*)(const void*)copied;
			const dos_disk_entry_list entries = dos_disk_listing_entries(again);
			DD_EXPECT_EQ_U64(t, 5, entries.len);
			if (entries.len == 5)
			{
				DD_EXPECT_STR(t, "\\COMMAND.COM", dos_disk_entry_path(again, &entries.p[2]));
				DD_EXPECT_EQ_U64(t, 25000, entries.p[2].size);
			}
		}
	}

	/* A file's bytes: refused as too small with its size and nothing written, then read whole. */
	uint8_t few[16];
	memset(few, 0x55, sizeof few);
	size_t size = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 dos_disk_read_file(&image, &volume, dos_test_str("\\COMMAND.COM"), &scratch,
	                                    dd_slice_u8_make(few, sizeof few), &size, &error));
	DD_EXPECT_EQ_U64(t, 25000, size);
	DD_EXPECT(t, few[0] == 0x55 && few[sizeof few - 1] == 0x55);
	DD_EXPECT_OK(t, dos_disk_read_file(&image, &volume, dos_test_str("\\COMMAND.COM"), &scratch,
	                                   dd_slice_u8_make(file_storage, 25000), &size, &error));
	DD_EXPECT_EQ_U64(t, 25000, size);
	dd_arena_free(&scratch);
}

/* ---- Every allocation refused ---------------------------------------------------------------------------------- */

static dd_status refused_floppy(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 0);
	dd_pack pack = dd_pack_alloc(alloc);
	const dos_disk_report* report = NULL;
	const dd_status status = dos_disk_build_floppy(360, dd_view_of(boot, sizeof boot), sample_files(),
	                                               dos_test_str("test disk"), sample_stamp(), &scratch,
	                                               dd_slice_u8_make(floppy_storage, FLOPPY_360), &pack, &report, NULL);
	if (status == DD_OK)
	{
		dd_block_free(&report->block, alloc);
	}
	dd_arena_free(&scratch);
	return status;
}

static dd_status refused_hard_disk(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	boot_records(boot, master);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 0);
	dos_test_sectors image;
	dos_test_sectors_init(&image, alloc);
	const dd_file_writer writer = dos_test_sectors_writer(&image);
	dos_disk_layout layout;
	memset(&layout, 0, sizeof layout);
	layout.megabytes = 20;
	layout.partition_megabytes = 10;
	dd_pack pack = dd_pack_alloc(alloc);
	const dos_disk_report* report = NULL;
	const dd_status status = dos_disk_build_hard_disk(&layout, dd_view_of(master, sizeof master),
	                                                  dd_view_of(boot, sizeof boot), sample_files(),
	                                                  dos_test_str("dos4z"), sample_stamp(), &scratch, &writer, &pack,
	                                                  &report, NULL);
	if (status == DD_OK)
	{
		dd_block_free(&report->block, alloc);
	}
	dos_test_sectors_free(&image);
	dd_arena_free(&scratch);
	return status;
}

/* The volumes, the listing of the first and a file from it, on the floppy built in floppy_storage. */
static dd_status refused_reads(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	dd_view_file view = {dd_view_u8_make(floppy_storage, FLOPPY_360)};
	const dd_file_reader image = dd_view_file_reader(&view);
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 0);
	dd_pack pack = dd_pack_alloc(alloc);
	const dos_disk_volumes* volumes = NULL;
	dd_status status = dos_disk_read_volumes(&image, &scratch, &pack, &volumes, NULL);
	if (status == DD_OK)
	{
		const dos_disk_volume_list list = dos_disk_volumes_list(volumes);
		const dos_disk_listing* listing = NULL;
		status = list.len == 1 ? dos_disk_list(&image, &list.p[0], &scratch, &pack, &listing, NULL) : DD_MALFORMED;
		if (status == DD_OK)
		{
			dd_block_free(&listing->block, alloc);
			size_t size = 0;
			status = dos_disk_read_file(&image, &list.p[0], dos_test_str("\\COMMAND.COM"), &scratch,
			                            dd_slice_u8_make(file_storage, sizeof file_storage), &size, NULL);
		}
		dd_block_free(&volumes->block, alloc);
	}
	dd_arena_free(&scratch);
	return status;
}

static void test_refuse_each(dd_test* t)
{
	dd_test_refuse_each(t, refused_floppy, NULL);
	dd_test_refuse_each(t, refused_hard_disk, NULL);

	/* The reads read a whole floppy, whatever a refused build left behind. */
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	report_copy report;
	const dd_status built = build_floppy(t, &scratch, 360, sample_files(), "test disk", &report, NULL);
	dd_arena_free(&scratch);
	if (DD_EXPECT_OK(t, built))
	{
		dd_test_refuse_each(t, refused_reads, NULL);
	}
}

/* ---- dimg's round trip -------------------------------------------------------------------------------------- */

/* A floppy and a hard disk made from stand-in DOS files - boot code ending 55h AAh, the boot sector's starting with the
   jump over its parameter block - dated and numbered from a fixed time, listed, and a file read back out of each. */
static void test_round_trip(dd_test* t)
{
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint8_t master[DOS_DISK_SECTOR_SIZE];
	memset(boot, ' ', sizeof boot);
	boot[0] = 0xeb; /* jmp short 3Eh / nop */
	boot[1] = 0x3c;
	boot[2] = 0x90;
	boot[510] = 0x55;
	boot[511] = 0xaa;
	memset(master, ' ', sizeof master);
	master[0] = 0xfa; /* cli */
	master[510] = 0x55;
	master[511] = 0xaa;
	static const char command[] = "the shell, which comes back out";
	dos_disk_file files[4];
	memset(files, 0, sizeof files);
	files[0].name = dos_test_str("IO.SYS");
	files[0].data = dd_string_bytes(dos_test_str("the BIOS"));
	files[0].system = true;
	files[1].name = dos_test_str("MSDOS.SYS");
	files[1].data = dd_string_bytes(dos_test_str("the kernel"));
	files[1].system = true;
	files[2].name = dos_test_str("COMMAND.COM");
	files[2].data = dd_string_bytes(dos_test_str(command));
	files[3].name = dos_test_str("extra.txt");
	files[3].data = dd_string_bytes(dos_test_str("a file given with -f"));
	const dos_view_disk_file list = {files, 4};
	/* What dimg -t 600000000 stamps: 1989-01-05 10:40:00, and the time as the serial number. */
	dos_disk_stamp stamp;
	stamp.date = (uint16_t)(9 << 9 | 1 << 5 | 5);
	stamp.time = (uint16_t)(10 << 11 | 40 << 5);
	stamp.serial = 600000000;
	dd_arena scratch;
	dd_arena_init_growable(&scratch, t->alloc, 0);
	dd_error error;
	memset(&error, 0, sizeof error);

	/* A 1.44 MB floppy. */
	dd_pack pack = dd_pack_alloc(t->alloc);
	const dos_disk_report* report = NULL;
	DD_EXPECT_OK(t, dos_disk_build_floppy(1440, dd_view_of(boot, sizeof boot), list, dos_test_str("MSDOS4"), stamp,
	                                      &scratch, dd_slice_u8_make(floppy_storage, sizeof floppy_storage), &pack,
	                                      &report, &error));
	if (report != NULL)
	{
		DD_EXPECT_EQ_U64(t, FLOPPY_1440, report->sectors * DOS_DISK_SECTOR_SIZE);
		dd_block_free(&report->block, t->alloc);
	}
	dd_view_file view = {dd_view_u8_make(floppy_storage, FLOPPY_1440)};
	const dd_file_reader floppy = dd_view_file_reader(&view);
	volumes_copy volumes;
	listing_copy entries;
	dd_view_u8 data;
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &floppy, &volumes, &error));
	if (DD_EXPECT_EQ_U64(t, 1, volumes.count))
	{
		DD_EXPECT_OK(t, list_entries(t, &scratch, &floppy, &volumes.v[0].volume, &entries, &error));
		DD_EXPECT(t, lists(&entries, "\\IO.SYS") && lists(&entries, "\\MSDOS.SYS") &&
		                 lists(&entries, "\\COMMAND.COM") && lists(&entries, "\\EXTRA.TXT"));
		DD_EXPECT_OK(t, read_file(&scratch, &floppy, &volumes.v[0].volume, "\\COMMAND.COM", &data, &error));
		DD_EXPECT_BYTES(t, files[2].data, data);
	}

	/* A hard disk behind FDISK's master boot record, from the same files. */
	dos_test_sectors image;
	dos_test_sectors_init(&image, t->alloc);
	const dd_file_reader disk = dos_test_sectors_reader(&image);
	const dd_file_writer writer = dos_test_sectors_writer(&image);
	dos_disk_layout layout;
	memset(&layout, 0, sizeof layout);
	layout.megabytes = 64;
	layout.partition_megabytes = 2047;
	pack = dd_pack_alloc(t->alloc);
	report = NULL;
	DD_EXPECT_OK(t, dos_disk_build_hard_disk(&layout, dd_view_of(master, sizeof master), dd_view_of(boot, sizeof boot),
	                                         list, dos_test_str("MSDOS4"), stamp, &scratch, &writer, &pack, &report,
	                                         &error));
	if (report != NULL)
	{
		dd_block_free(&report->block, t->alloc);
	}
	DD_EXPECT_OK(t, read_volumes(t, &scratch, &disk, &volumes, &error));
	/* Volume C:, and no stray partition with no DOS drive. */
	if (DD_EXPECT_EQ_U64(t, 1, volumes.count) && DD_EXPECT_EQ_U64(t, 'C', volumes.v[0].volume.drive))
	{
		DD_EXPECT_OK(t, list_entries(t, &scratch, &disk, &volumes.v[0].volume, &entries, &error));
		DD_EXPECT(t, lists(&entries, "\\COMMAND.COM"));
		DD_EXPECT_OK(t, read_file(&scratch, &disk, &volumes.v[0].volume, "\\COMMAND.COM", &data, &error));
		DD_EXPECT_BYTES(t, files[2].data, data);
	}
	dos_test_sectors_free(&image);
	dd_arena_free(&scratch);
}

static const dd_test_case cases[] = {
	{"name_83", test_name_83},
	{"floppy", test_floppy},
	{"floppy_read", test_floppy_read},
	{"floppy_damaged", test_floppy_damaged},
	{"floppy_limits", test_floppy_limits},
	{"floppy_cut", test_floppy_cut},
	{"floppy_cluster_out", test_floppy_cluster_out},
	{"hard_disk", test_hard_disk},
	{"hard_disk_tables", test_hard_disk_tables},
	{"hard_disk_damaged", test_hard_disk_damaged},
	{"large_disk", test_large_disk},
	{"report_results", test_report_results},
	{"read_results", test_read_results},
	{"refuse_each", test_refuse_each},
	{"round_trip", test_round_trip},
};

const dd_test_suite dos_disk_suite = {"disk", cases, sizeof cases / sizeof cases[0]};
