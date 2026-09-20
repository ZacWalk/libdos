/* libdos by Zac Walker
 *
 * See libdos/disk-image.h. A hard disk follows what DOS 4.0's own FDISK and FORMAT
 * make: FDISK's cylinder alignment and partition types, and the cluster size
 * and FAT that IO.SYS's DiskTable2 gives a volume of each size.
 */

#include "libdos/disk-image.h"

#include "dos-base.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	DOS_DISK_HARD_SECTORS_PER_TRACK = 63,
	DOS_DISK_HARD_ROOT_ENTRIES = 512,
	DOS_DISK_HARD_VOLUMES = 24,   /* C: to Z: */
	DOS_DISK_EXTENDED_LINKS = 64, /* the most links in an extended partition's chain */
	DOS_DISK_DIRECTORY_DEPTH = 32 /* a directory nested deeper than this is broken */
};

/* 65524 clusters of 64 sectors. */
static const uint64_t largest_volume = UINT64_C(4194144);
/* The most bytes a listing holds: a ref reaches 4 GB. */
static const uint64_t block_limit = UINT64_C(0xffffff00);

_Static_assert(sizeof(dos_disk_volume) == 40, "a volume record is 40 bytes");
_Static_assert(sizeof(dos_disk_entry) == 20, "a listing entry is 20 bytes");
_Static_assert(sizeof(dos_disk_report) == 48, "a report is 48 bytes");
_Static_assert(sizeof(dos_disk_volumes) == 24, "a volume list is 24 bytes");
_Static_assert(sizeof(dos_disk_listing) == 24, "a listing is 24 bytes");

/* A floppy's geometry, and the FAT and root directory DOS 4.0 gives it. */
typedef struct floppy_format
{
	uint32_t kilobytes;
	uint32_t sectors_per_track;
	uint32_t tracks;
	uint32_t sectors_per_cluster;
	uint32_t root_entries;
	uint32_t sectors_per_fat;
	uint8_t media;
} floppy_format;

static const floppy_format floppy_formats[] = {
	{360, 9, 40, 2, 112, 2, 0xfd},
	{1440, 18, 80, 1, 224, 9, 0xf0},
};

/* A volume as the drafts hold it: the fields of its record, and its label's bytes. */
typedef struct draft_volume
{
	uint64_t start;
	uint64_t sectors;
	uint32_t sectors_per_cluster;
	uint32_t clusters;
	uint32_t free_clusters;
	uint8_t type;
	uint8_t drive;
	uint8_t formatted;
	uint8_t fat16;
	uint8_t label[11]; /* padded with spaces, as the boot sector holds it */
	uint8_t label_len; /* the label without its trailing spaces */
} draft_volume;

typedef struct draft_volume_list
{
	const draft_volume* p;
	size_t len;
} draft_volume_list;

typedef struct draft_report
{
	uint64_t sectors;
	uint32_t cylinders;
	uint32_t heads;
	uint32_t sectors_per_track;
	draft_volume_list volumes;
} draft_report;

typedef struct draft_entry
{
	dd_string path;
	uint32_t size;
	uint16_t date;
	uint16_t time;
	uint8_t attributes;
} draft_entry;

typedef struct draft_entry_list
{
	const draft_entry* p;
	size_t len;
} draft_entry_list;

/* A list grown in scratch: count records of size bytes, in a buffer with room for cap of them. */
typedef struct disk_list
{
	uint8_t* p;
	size_t count;
	size_t cap;
} disk_list;

/* A volume being built. File data goes straight to the image; the FAT and the root directory are held until
   write_volume. */
typedef struct builder
{
	const dd_file_writer* image;
	dos_disk_stamp stamp;
	dd_arena* arena;
	draft_volume info;
	uint32_t sectors_per_fat;
	uint32_t root_entries;
	uint8_t media;
	uint32_t next_cluster;
	uint32_t last_cluster; /* the highest a file may use */
	uint32_t entries;
	dd_slice_u8 fat;     /* sectors_per_fat sectors */
	dd_slice_u8 root;    /* root_entries directory entries */
	dd_slice_u8 cluster; /* one cluster's bytes, on their way to the image */
} builder;

/* What a volume's boot sector says about where everything is. */
typedef struct fat_layout
{
	uint64_t sectors;
	uint32_t sectors_per_cluster;
	uint32_t sectors_per_fat;
	uint32_t root_entries;
	uint64_t fat_start; // absolute sectors
	uint64_t root_start;
	uint64_t data_start;
	uint32_t clusters;
	bool fat16;
} fat_layout;

/* A directory entry, read field by field from the image. */
typedef struct disk_entry
{
	uint8_t name[11]; /* eight and three, padded with spaces: E5h first for a deleted entry, 0 for the end */
	uint8_t attributes;
	uint16_t time;
	uint16_t date;
	uint16_t cluster;
	uint32_t size;
} disk_entry;

/* An entry of a partition table, read field by field from its sector. */
typedef struct partition_entry
{
	uint8_t type;
	uint32_t start; /* relative to where the table's base is */
	uint32_t sectors;
} partition_entry;

/* The four entries of a master or extended boot record's partition table. */
typedef struct partition_table
{
	partition_entry entries[4];
} partition_table;

/* A volume open for reading: its layout, its FAT, and the clusters a chain read has been through. */
typedef struct volume_io
{
	fat_layout f;
	dd_view_u8 fat;
	dd_slice_u8 seen; /* a flag per cluster, cleared for each chain */
} volume_io;

/* A directory being listed: its bytes, a reader at the next entry to look at, and its path. */
typedef struct listing_frame
{
	disk_list data;
	dd_reader entries;
	dd_string path;
} listing_frame;

/* A listing under way: its scratch, its volume, the directories listed so far, and the draft of its entries. */
typedef struct lister
{
	dd_arena* arena;
	const dd_file_reader* image;
	const volume_io* io;
	dd_slice_u8 listed; /* a flag per cluster: a directory several entries point at is listed once */
	disk_list entries;  /* draft_entry records */
	uint64_t bytes;     /* what the entries so far would pack into */
} lister;

/* Failures say why in error, when the caller gave one, and return their status. */
static dd_status fail_text(dd_error* error, dd_status status, const char* text)
{
	if (error != NULL)
	{
		error->status = status;
		snprintf(error->text, sizeof error->text, "%s", text);
	}
	return status;
}

static dd_status fail_name(dd_error* error, dd_status status, const char* before, dd_string name, const char* after)
{
	if (error != NULL)
	{
		error->status = status;
		snprintf(error->text, sizeof error->text, "%s%.*s%s", before, (int)name.len,
		         name.p != NULL ? (const char*)name.p : "", after);
	}
	return status;
}

static dd_status fail_number(dd_error* error, dd_status status, const char* before, uint64_t value, const char* after)
{
	if (error != NULL)
	{
		error->status = status;
		snprintf(error->text, sizeof error->text, "%s%" PRIu64 "%s", before, value, after);
	}
	return status;
}

static dd_status out_of_memory(dd_error* error)
{
	return fail_text(error, DD_NO_MEMORY, "out of memory");
}

/* A result the pack could not place: too small a buffer and no allocator, an allocator that refused, or one past 4 GB. */
static dd_status pack_failed(dd_error* error, dd_status status, const dd_pack* pack)
{
	return fail_number(error, status, "the result needs ", pack->needed, " bytes");
}

static dd_status image_write(const dd_file_writer* image, uint64_t offset, dd_view_u8 data)
{
	return image->write_at(image->ctx, offset, data);
}

static dd_status image_read(const dd_file_reader* image, uint64_t offset, dd_slice_u8 out)
{
	return dd_file_read_exact(image, offset, out);
}

static uint8_t upper(uint8_t c)
{
	return (uint8_t)(c >= 'a' && c <= 'z' ? c - ('a' - 'A') : c);
}

static bool is_separator(uint8_t c)
{
	return c == '\\' || c == '/';
}

/* Little-endian fields at a place in a sector or an entry: the low byte of value, then the next. */
static void put8(dd_slice_u8 bytes, size_t at, uint32_t value)
{
	DOS_CHECK(bytes.p != NULL && at < bytes.len);
	bytes.p[at] = (uint8_t)value;
}

static void put16(dd_slice_u8 bytes, size_t at, uint32_t value)
{
	put8(bytes, at, value);
	put8(bytes, at + 1, value >> 8);
}

static void put32(dd_slice_u8 bytes, size_t at, uint32_t value)
{
	put16(bytes, at, value);
	put16(bytes, at + 2, value >> 16);
}

/* The bits of the byte at `at` that keep leaves clear, from value; the others as they were. */
static void put8_bits(dd_slice_u8 bytes, size_t at, uint32_t value, uint32_t keep)
{
	DOS_CHECK(bytes.p != NULL && at < bytes.len);
	bytes.p[at] = (uint8_t)(((uint32_t)bytes.p[at] & keep) | (value & ~keep));
}

/* Whether the flag at `at` is set, in a table of flags the reader keeps for itself, a byte a cluster. */
static bool flag_set(dd_slice_u8 flags, size_t at)
{
	DOS_CHECK(at < flags.len);
	return flags.p[at] != 0;
}

/* The length of text without the spaces it ends in. */
static size_t trimmed_length(dd_view_u8 text)
{
	size_t length = text.len;
	while (length > 0 && text.p[length - 1] == ' ')
	{
		--length;
	}
	return length;
}

static uint64_t min_u64(uint64_t a, uint64_t b)
{
	return a < b ? a : b;
}

static uint64_t max_u64(uint64_t a, uint64_t b)
{
	return a > b ? a : b;
}

/* The bytes of a list of bytes. */
static dd_view_u8 list_bytes(const disk_list* list)
{
	return dd_view_u8_make(list->p, list->count);
}

/* The directory entry at the reader, which moves past it: false, with the reader failed, for one cut short. */
static bool read_entry(dd_reader* r, disk_entry* e)
{
	const dd_view_u8 name = dd_read_bytes(r, sizeof e->name);
	e->attributes = dd_read_u8(r);
	dd_read_skip(r, 10); /* reserved: later DOSes keep the creation and access times here */
	e->time = dd_read_u16le(r);
	e->date = dd_read_u16le(r);
	e->cluster = dd_read_u16le(r);
	e->size = dd_read_u32le(r);
	if (r->failed)
	{
		return false;
	}
	memcpy(e->name, name.p, sizeof e->name);
	return true;
}

/* The next entry of a directory, from the reader: false at the directory's end - its bytes used up, an entry cut short,
   or one whose name starts with 0, after which DOS looks no further. */
static bool next_entry(dd_reader* r, disk_entry* e)
{
	return read_entry(r, e) && e->name[0] != 0;
}

/* A directory entry's name as NAME.EXT with its spaces trimmed, written to out, which holds twelve bytes: the name, in
   out. */
static dd_string entry_name(const disk_entry* e, dd_slice_u8 out)
{
	DOS_CHECK(out.len >= 12);
	uint8_t name[8];
	memcpy(name, e->name, sizeof name);
	if (name[0] == 0x05)
	{
		name[0] = 0xe5; // a name really starting with E5h, which marks a deleted entry
	}
	size_t length = trimmed_length(dos_view_u8_make(name, sizeof name));
	memcpy(out.p, name, length);
	const dd_view_u8 all = dos_view_u8_make(e->name, sizeof e->name);
	const dd_view_u8 extension = dos_view_u8_sub(all, 8, trimmed_length(dos_view_u8_sub(all, 8, 3)));
	if (extension.len != 0)
	{
		put8(out, length++, '.');
		dos_slice_u8_copy(dos_slice_u8_sub(out, length, extension.len), extension);
		length += extension.len;
	}
	return dos_string_make(out.p, length);
}

static bool live_entry(const disk_entry* e)
{
	return e->name[0] != 0xe5 && e->attributes != 0x0f && (e->attributes & 0x08) == 0;
}

static bool name_matches(dd_view_u8 wanted, const disk_entry* e)
{
	DOS_CHECK(wanted.len == sizeof e->name);
	for (size_t i = 0; i < wanted.len; ++i)
	{
		// A stored 05h stands for a name that really starts with E5h, as the listing shows it; either spelling of
		// the wanted name finds it.
		const uint8_t want = i == 0 && wanted.p[i] == 0x05 ? 0xe5 : wanted.p[i];
		const uint8_t have = i == 0 && e->name[i] == 0x05 ? 0xe5 : upper(e->name[i]);
		if (want != have)
		{
			return false;
		}
	}
	return true;
}

/* Room for `more` records at the end of list, growing its buffer in scratch. Returns the first of them, which stays
   valid until the list grows again; null when the scratch cannot grow. */
static uint8_t* disk_list_reserve(dd_arena* a, disk_list* list, size_t size, size_t more)
{
	size_t need;
	size_t cap;
	size_t bytes;
	size_t old_bytes;
	uint8_t* at;
	if (!dd_add_size(list->count, more, &need))
	{
		return NULL;
	}
	if (need > list->cap)
	{
		if (!dd_mul_size(list->cap, 2, &cap) || cap < need)
		{
			cap = need;
		}
		if (!dd_mul_size(cap, size, &bytes) || !dd_mul_size(list->cap, size, &old_bytes))
		{
			return NULL;
		}
		at = dd_arena_grow(a, list->p, old_bytes, bytes, 8);
		if (at == NULL)
		{
			return NULL;
		}
		list->p = at;
		list->cap = cap;
	}
	at = list->p + list->count * size;
	list->count = need;
	return at;
}

static draft_volume* volume_at(disk_list* list, size_t i)
{
	return (draft_volume*)list->p + i;
}

static const floppy_format* floppy_for(uint32_t kilobytes)
{
	size_t i;
	for (i = 0; i < sizeof floppy_formats / sizeof floppy_formats[0]; ++i)
	{
		if (floppy_formats[i].kilobytes == kilobytes)
		{
			return &floppy_formats[i];
		}
	}
	return NULL;
}

size_t dos_disk_floppy_size(uint32_t kilobytes)
{
	const floppy_format* format = floppy_for(kilobytes);
	if (format == NULL)
	{
		return 0;
	}
	return (size_t)format->sectors_per_track * 2 * format->tracks * DOS_DISK_SECTOR_SIZE;
}

void dos_disk_name_83(dd_string name, dd_slice_u8 out)
{
	size_t start = 0;
	size_t dot = 0;
	bool has_dot = false;
	size_t stem;
	size_t i;
	dd_string base;
	DOS_CHECK(out.len >= 11);
	memset(out.p, ' ', 11);
	for (i = 0; i < name.len; ++i)
	{
		if (is_separator(name.p[i]))
		{
			start = i + 1;
		}
	}
	base = dos_string_sub(name, start, name.len - start);
	for (i = 0; i < base.len; ++i)
	{
		if (base.p[i] == '.')
		{
			dot = i;
			has_dot = true;
		}
	}
	stem = has_dot ? dot : base.len;
	if (stem > 8)
	{
		stem = 8;
	}
	for (i = 0; i < stem; ++i)
	{
		out.p[i] = upper(base.p[i]);
	}
	if (has_dot)
	{
		for (i = 0; i < 3 && dot + 1 + i < base.len; ++i)
		{
			out.p[8 + i] = upper(base.p[dot + 1 + i]);
		}
	}
}

/* The records of a volume list, each label's text following them in the block. */
static dd_span pack_volume_records(dd_packer* p, draft_volume_list volumes)
{
	const dd_span list = dd_pack_array(p, volumes.len, sizeof(dos_disk_volume), _Alignof(dos_disk_volume));
	dos_disk_volume* records = dd_packer_records(p, list);
	size_t i;
	for (i = 0; i < volumes.len; ++i)
	{
		const draft_volume* v = &volumes.p[i];
		const dd_ref label = dd_pack_string(p, dos_string_make(v->label, v->label_len));
		if (records == NULL)
		{
			continue;
		}
		records[i].start = v->start;
		records[i].sectors = v->sectors;
		records[i].sectors_per_cluster = v->sectors_per_cluster;
		records[i].clusters = v->clusters;
		records[i].free_clusters = v->free_clusters;
		records[i].label = label;
		records[i].type = v->type;
		records[i].drive = v->drive;
		records[i].formatted = v->formatted;
		records[i].fat16 = v->fat16;
	}
	return list;
}

static void layout_volumes(dd_packer* p, const void* draft)
{
	const draft_volume_list* volumes = draft;
	const dd_ref self = dd_pack_space(p, sizeof(dos_disk_volumes), 8);
	const dd_span list = pack_volume_records(p, *volumes);
	dos_disk_volumes* result = dd_packer_at(p, self);
	if (result != NULL)
	{
		result->volumes = list;
	}
}

static void layout_report(dd_packer* p, const void* draft)
{
	const draft_report* report = draft;
	const dd_ref self = dd_pack_space(p, sizeof(dos_disk_report), 8);
	const dd_span list = pack_volume_records(p, report->volumes);
	dos_disk_report* result = dd_packer_at(p, self);
	if (result == NULL)
	{
		return;
	}
	result->sectors = report->sectors;
	result->cylinders = report->cylinders;
	result->heads = report->heads;
	result->sectors_per_track = report->sectors_per_track;
	result->volumes = list;
}

static void layout_listing(dd_packer* p, const void* draft)
{
	const draft_entry_list* entries = draft;
	const dd_ref self = dd_pack_space(p, sizeof(dos_disk_listing), 8);
	const dd_span list = dd_pack_array(p, entries->len, sizeof(dos_disk_entry), _Alignof(dos_disk_entry));
	dos_disk_entry* records = dd_packer_records(p, list);
	dos_disk_listing* result;
	size_t i;
	for (i = 0; i < entries->len; ++i)
	{
		const dd_ref path = dd_pack_string(p, entries->p[i].path);
		if (records == NULL)
		{
			continue;
		}
		records[i].path = path;
		records[i].size = entries->p[i].size;
		records[i].date = entries->p[i].date;
		records[i].time = entries->p[i].time;
		records[i].attributes = entries->p[i].attributes;
	}
	result = dd_packer_at(p, self);
	if (result != NULL)
	{
		result->entries = list;
	}
}

static dd_status pack_volumes(const draft_volume_list* volumes, dd_pack* pack, const dos_disk_volumes** out,
                              dd_error* error)
{
	const dd_block* block = NULL;
	const dd_status status = dd_pack_make(layout_volumes, volumes, DOS_DISK_VOLUMES_MAGIC, DOS_DISK_VOLUMES_VERSION,
	                                      pack, &block);
	if (status != DD_OK)
	{
		return pack_failed(error, status, pack);
	}
	*out = (const dos_disk_volumes*)block;
	return DD_OK;
}

static dd_status pack_report(const draft_report* report, dd_pack* pack, const dos_disk_report** out, dd_error* error)
{
	const dd_block* block = NULL;
	const dd_status status = dd_pack_make(layout_report, report, DOS_DISK_REPORT_MAGIC, DOS_DISK_REPORT_VERSION, pack,
	                                      &block);
	if (status != DD_OK)
	{
		return pack_failed(error, status, pack);
	}
	*out = (const dos_disk_report*)block;
	return DD_OK;
}

static dd_status pack_listing(const draft_entry_list* entries, dd_pack* pack, const dos_disk_listing** out,
                              dd_error* error)
{
	const dd_block* block = NULL;
	const dd_status status = dd_pack_make(layout_listing, entries, DOS_DISK_LISTING_MAGIC, DOS_DISK_LISTING_VERSION,
	                                      pack, &block);
	if (status != DD_OK)
	{
		return pack_failed(error, status, pack);
	}
	*out = (const dos_disk_listing*)block;
	return DD_OK;
}

dos_disk_volume_list dos_disk_report_volumes(const dos_disk_report* r)
{
	dos_disk_volume_list list;
	size_t count = 0;
	list.p = dd_block_array(&r->block, r->volumes, sizeof(dos_disk_volume), _Alignof(dos_disk_volume), &count);
	list.len = count;
	return list;
}

dos_disk_volume_list dos_disk_volumes_list(const dos_disk_volumes* v)
{
	dos_disk_volume_list list;
	size_t count = 0;
	list.p = dd_block_array(&v->block, v->volumes, sizeof(dos_disk_volume), _Alignof(dos_disk_volume), &count);
	list.len = count;
	return list;
}

dos_disk_entry_list dos_disk_listing_entries(const dos_disk_listing* l)
{
	dos_disk_entry_list list;
	size_t count = 0;
	list.p = dd_block_array(&l->block, l->entries, sizeof(dos_disk_entry), _Alignof(dos_disk_entry), &count);
	list.len = count;
	return list;
}

dd_string dos_disk_volume_label(const dd_block* block, const dos_disk_volume* volume)
{
	return dd_block_string(block, volume->label);
}

dd_string dos_disk_entry_path(const dos_disk_listing* l, const dos_disk_entry* entry)
{
	return dd_block_string(&l->block, entry->path);
}

/* The sector the clusters start at: after the boot sector, the two FATs and the root directory. */
static uint64_t builder_data_start(const builder* b)
{
	return b->info.start + 1 + UINT64_C(2) * b->sectors_per_fat + b->root_entries * 32 / DOS_DISK_SECTOR_SIZE;
}

/* One reserved sector, two FATs, the root directory, then the clusters. */
static dd_status begin_volume(builder* b, uint64_t start, uint64_t sectors, uint32_t sectors_per_cluster,
                              uint32_t sectors_per_fat, uint32_t root_entries, uint8_t media, bool fat16,
                              dd_error* error)
{
	const uint64_t reserved = 1 + UINT64_C(2) * sectors_per_fat + root_entries * 32 / DOS_DISK_SECTOR_SIZE;
	const uint32_t fat_entries = fat16 ? sectors_per_fat * (DOS_DISK_SECTOR_SIZE / 2)
	                                   : sectors_per_fat * DOS_DISK_SECTOR_SIZE * 2 / 3;
	const uint32_t limit = fat_entries - 1;
	const uint32_t clusters = (uint32_t)((sectors - reserved) / sectors_per_cluster);

	memset(&b->info, 0, sizeof b->info);
	b->info.start = start;
	b->info.sectors = sectors;
	b->info.formatted = 1;
	b->info.fat16 = fat16;
	b->info.sectors_per_cluster = sectors_per_cluster;
	b->info.clusters = clusters;
	b->info.free_clusters = clusters;
	b->sectors_per_fat = sectors_per_fat;
	b->root_entries = root_entries;
	b->media = media;
	b->next_cluster = 2;
	// DOS's FAT size leaves the last cluster without an entry on some
	// volumes - it counts the clusters but not the two entries before
	// them - so a file never takes a cluster the FAT cannot hold.
	b->last_cluster = clusters + 1 < limit ? clusters + 1 : limit;
	b->entries = 0;
	memset(b->info.label, ' ', sizeof b->info.label);
	const size_t cluster_bytes = (size_t)sectors_per_cluster * DOS_DISK_SECTOR_SIZE;
	b->fat = dd_arena_bytes(b->arena, (size_t)sectors_per_fat * DOS_DISK_SECTOR_SIZE);
	b->root = dd_arena_bytes(b->arena, (size_t)root_entries * 32);
	b->cluster = dd_slice_u8_make(dd_arena_alloc_uninit(b->arena, cluster_bytes, 1), cluster_bytes);
	if (b->fat.p == NULL || b->root.p == NULL || b->cluster.p == NULL)
	{
		return out_of_memory(error);
	}
	put8(b->fat, 0, media);
	put8(b->fat, 1, 0xff);
	put8(b->fat, 2, 0xff);
	if (fat16)
	{
		put8(b->fat, 3, 0xff);
	}
	return DD_OK;
}

static void set_fat(builder* b, uint32_t cluster, uint32_t value)
{
	if (b->info.fat16)
	{
		put16(b->fat, (size_t)cluster * 2, value);
		return;
	}
	const size_t at = (size_t)cluster + cluster / 2;
	if ((cluster & 1) != 0)
	{
		put8_bits(b->fat, at, value << 4, 0x0f);
		put8(b->fat, at + 1, value >> 4);
	}
	else
	{
		put8(b->fat, at, value);
		put8_bits(b->fat, at + 1, value >> 8, 0xf0);
	}
}

/* The next entry of the root directory, with the volume's date and time: empty when the directory is full. */
static dd_slice_u8 new_entry(builder* b)
{
	if (b->entries >= b->root_entries)
	{
		return dd_slice_u8_make(NULL, 0);
	}
	const dd_slice_u8 entry = dos_slice_u8_sub(b->root, (size_t)b->entries * 32, 32);
	++b->entries;
	put16(entry, 22, b->stamp.time);
	put16(entry, 24, b->stamp.date);
	return entry;
}

/* Files are never deleted from a volume being built, so every one is contiguous - which IO.SYS has to be. */
static dd_status add_file(builder* b, const dos_disk_file* file, dd_error* error)
{
	uint8_t name[11];
	dos_disk_name_83(file->name, dos_slice_u8_make(name, sizeof name));
	for (uint32_t j = 0; j < b->entries; ++j)
	{
		const dd_slice_u8 older = dos_slice_u8_sub(b->root, (size_t)j * 32, 32);
		if (older.p[11] != 0x08 && memcmp(older.p, name, sizeof name) == 0)
		{
			return fail_name(error, DD_EXISTS, "duplicate DOS 8.3 name for ", file->name, "");
		}
	}
	if (b->entries >= b->root_entries)
	{
		return fail_text(error, DD_LIMIT, "the root directory is full");
	}
	const uint32_t cluster_bytes = b->info.sectors_per_cluster * DOS_DISK_SECTOR_SIZE;
	const uint64_t count = file->data.len / cluster_bytes + (file->data.len % cluster_bytes != 0 ? 1u : 0u);
	uint64_t i;
	if ((uint64_t)b->next_cluster + count > (uint64_t)b->last_cluster + 1)
	{
		return fail_name(error, DD_LIMIT, "the volume is full: no room for ", file->name, "");
	}
	for (i = 0; i < count; ++i)
	{
		const uint32_t number = b->next_cluster + (uint32_t)i;
		const size_t offset = (size_t)i * cluster_bytes;
		size_t length = file->data.len - offset;
		const uint64_t sector = builder_data_start(b) + (uint64_t)(number - 2) * b->info.sectors_per_cluster;
		uint32_t next;
		if (length > cluster_bytes)
		{
			length = cluster_bytes;
		}
		dos_slice_u8_copy(b->cluster, dos_view_u8_sub(file->data, offset, length));
		dos_slice_u8_fill(dos_slice_u8_sub(b->cluster, length, cluster_bytes - length), 0);
		const dd_status written = image_write(b->image, sector * DOS_DISK_SECTOR_SIZE, dd_slice_u8_view(b->cluster));
		if (written != DD_OK)
		{
			return fail_name(error, written, "cannot write ", file->name, "");
		}
		next = i + 1 < count ? number + 1 : b->info.fat16 ? 0xffffu : 0xfffu;
		set_fat(b, number, next);
	}
	const dd_slice_u8 entry = new_entry(b);
	dos_slice_u8_copy(entry, dos_view_u8_make(name, sizeof name));
	put8(entry, 11, file->system ? 0x07 : 0x20);
	put16(entry, 26, count != 0 ? b->next_cluster : 0);
	put32(entry, 28, (uint32_t)file->data.len);
	b->next_cluster += (uint32_t)count;
	b->info.free_clusters -= (uint32_t)count;
	return DD_OK;
}

static dd_status add_label(builder* b, dd_string text, dd_error* error)
{
	for (size_t i = 0; i < sizeof b->info.label && i < text.len; ++i)
	{
		b->info.label[i] = upper(text.p[i]);
	}
	const dd_slice_u8 entry = new_entry(b);
	if (entry.len == 0)
	{
		return fail_text(error, DD_LIMIT, "the root directory is full");
	}
	const dd_view_u8 label = dos_view_u8_make(b->info.label, sizeof b->info.label);
	dos_slice_u8_copy(entry, label);
	put8(entry, 11, 0x08);
	b->info.label_len = (uint8_t)trimmed_length(label);
	return DD_OK;
}

static dd_status fill_volume(builder* b, dos_view_disk_file files, dd_string label, dd_error* error)
{
	size_t i = 0;
	dd_status status;
	for (; i < files.len && files.p[i].system; ++i)
	{
		status = add_file(b, &files.p[i], error);
		if (status != DD_OK)
		{
			return status;
		}
	}
	status = add_label(b, label, error);
	if (status != DD_OK)
	{
		return status;
	}
	for (; i < files.len; ++i)
	{
		status = add_file(b, &files.p[i], error);
		if (status != DD_OK)
		{
			return status;
		}
	}
	return DD_OK;
}

/* The boot sector with its parameter block filled in, both FATs and the root directory. */
static dd_status write_volume(builder* b, dd_view_u8 boot_sector, uint32_t heads, uint32_t sectors_per_track,
                              uint8_t drive, dd_error* error)
{
	uint8_t storage[DOS_DISK_SECTOR_SIZE];
	const dd_slice_u8 boot = dos_slice_u8_make(storage, sizeof storage);
	const uint64_t sectors = b->info.sectors;
	const uint64_t offset = b->info.start * DOS_DISK_SECTOR_SIZE;
	const dd_view_u8 fat = dd_slice_u8_view(b->fat);
	dos_slice_u8_copy(boot, dos_view_u8_sub(boot_sector, 0, boot.len));
	put16(boot, 11, DOS_DISK_SECTOR_SIZE);
	put8(boot, 13, b->info.sectors_per_cluster);
	put16(boot, 14, 1);
	put8(boot, 16, 2);
	put16(boot, 17, b->root_entries);
	put16(boot, 19, sectors < 65536 ? (uint32_t)sectors : 0);
	put8(boot, 21, b->media);
	put16(boot, 22, b->sectors_per_fat);
	put16(boot, 24, sectors_per_track);
	put16(boot, 26, heads);
	put32(boot, 28, (uint32_t)b->info.start); // hidden sectors: those before the volume
	put32(boot, 32, sectors < 65536 ? 0 : (uint32_t)sectors);
	put8(boot, 36, drive);
	put8(boot, 37, 0);
	put8(boot, 38, 0x29); // the serial number, label and file system type follow
	put32(boot, 39, b->stamp.serial + (uint32_t)b->info.start);
	dos_slice_u8_copy(dos_slice_u8_sub(boot, 43, sizeof b->info.label),
	                  dos_view_u8_make(b->info.label, sizeof b->info.label));
	dos_slice_u8_copy(dos_slice_u8_sub(boot, 54, 8),
	                  dd_string_bytes(b->info.fat16 ? (dd_string)DD_STR("FAT16   ") : (dd_string)DD_STR("FAT12   ")));
	dd_status status = image_write(b->image, offset, dd_slice_u8_view(boot));
	if (status == DD_OK)
	{
		status = image_write(b->image, offset + DOS_DISK_SECTOR_SIZE, fat);
	}
	if (status == DD_OK)
	{
		status = image_write(b->image, offset + DOS_DISK_SECTOR_SIZE + fat.len, fat);
	}
	if (status == DD_OK)
	{
		status = image_write(b->image, offset + DOS_DISK_SECTOR_SIZE + 2 * (uint64_t)fat.len,
		                     dd_slice_u8_view(b->root));
	}
	if (status != DD_OK)
	{
		return fail_number(error, status, "cannot write the volume at sector ", b->info.start, "");
	}
	return DD_OK;
}

/* FORMAT's choice for a hard disk volume of this size: the cluster size from DiskTable2, and a FAT just big enough for
   the clusters that leaves. */
static dd_status begin_hard_disk_volume(builder* b, uint64_t start, uint64_t sectors, dd_error* error)
{
	static const struct
	{
		uint64_t most;
		uint32_t sectors_per_cluster;
	} table[] = {
		{32680, 8}, {0x40000, 4}, {0x80000, 8}, {0x100000, 16}, {0x200000, 32}, {UINT64_C(4194144), 64},
	};
	size_t i = 0;
	uint32_t sectors_per_cluster;
	uint32_t sectors_per_fat;
	bool fat16;
	while (i + 1 < sizeof table / sizeof table[0] && sectors > table[i].most)
	{
		++i;
	}
	sectors_per_cluster = table[i].sectors_per_cluster;
	fat16 = sectors > 32680;
	if (fat16)
	{
		const uint64_t per_fat_sector = UINT64_C(256) * sectors_per_cluster + 2;
		sectors_per_fat = (uint32_t)((sectors - 1 - 32 + per_fat_sector - 1) / per_fat_sector);
	}
	else
	{
		const uint64_t clusters = ((sectors + sectors_per_cluster - 1) / sectors_per_cluster + 1) & ~UINT64_C(1);
		sectors_per_fat = (uint32_t)((clusters + clusters / 2 + 511) / 512);
	}
	return begin_volume(b, start, sectors, sectors_per_cluster, sectors_per_fat, DOS_DISK_HARD_ROOT_ENTRIES, 0xf8,
	                    fat16, error);
}

/* A partition table entry's CHS address, at `at` in the entry. Beyond cylinder 1023 the largest is stored, as
   partitioners that know LBA do. */
static void put_chs(dd_slice_u8 entry, size_t at, uint64_t lba, uint32_t heads, uint32_t sectors_per_track)
{
	uint32_t cylinder = (uint32_t)min_u64(lba / ((uint64_t)heads * sectors_per_track), 1024);
	uint32_t head = (uint32_t)(lba / sectors_per_track % heads);
	uint32_t number = (uint32_t)(lba % sectors_per_track) + 1;
	if (cylinder > 1023)
	{
		cylinder = 1023;
		head = heads - 1;
		number = sectors_per_track;
	}
	put8(entry, at, head);
	put8(entry, at + 1, number | (cylinder >> 2 & 0xc0));
	put8(entry, at + 2, cylinder);
}

/* One of the four entries of a partition table, its 16 bytes. */
static void put_partition(dd_slice_u8 entry, bool active, uint8_t type, uint64_t start, uint64_t relative,
                          uint64_t count, uint32_t heads, uint32_t sectors_per_track)
{
	DOS_CHECK(entry.len == 16);
	put8(entry, 0, active ? 0x80 : 0x00);
	put_chs(entry, 1, start, heads, sectors_per_track);
	put8(entry, 4, type);
	put_chs(entry, 5, start + count - 1, heads, sectors_per_track);
	put32(entry, 8, (uint32_t)relative);
	put32(entry, 12, (uint32_t)count);
}

/* The partition type DOS 4.0's FDISK gives a volume of this size. */
static uint8_t partition_type(uint64_t sectors, bool lba)
{
	if (sectors <= 32680)
	{
		return 0x01;
	}
	if (lba)
	{
		return 0x0e;
	}
	return (uint8_t)(sectors <= 65535 ? 0x04 : 0x06);
}

static dd_status build_floppy(dd_arena* a, uint32_t kilobytes, dd_view_u8 boot_sector, dos_view_disk_file files,
                              dd_string label, dos_disk_stamp stamp, dd_slice_u8 image, dd_pack* pack,
                              const dos_disk_report** report, dd_error* error)
{
	const floppy_format* format = floppy_for(kilobytes);
	const size_t size = dos_disk_floppy_size(kilobytes);
	dd_memory_file memory;
	dd_file_writer writer;
	builder b;
	draft_report draft;
	uint64_t sectors;
	dd_status status;
	if (format == NULL)
	{
		return fail_text(error, DD_INVALID_ARGUMENT, "a floppy is 360 or 1440 KB");
	}
	if (boot_sector.len < DOS_DISK_SECTOR_SIZE)
	{
		return fail_text(error, DD_INVALID_ARGUMENT, "the boot sector is 512 bytes");
	}
	if (image.len < size)
	{
		return fail_number(error, DD_TOO_SMALL, "the image is ", size, " bytes");
	}
	sectors = (uint64_t)format->sectors_per_track * 2 * format->tracks;
	// The sectors go into the caller's memory as they are made, through a file over it.
	const dd_slice_u8 floppy = dos_slice_u8_sub(image, 0, size);
	dos_slice_u8_fill(floppy, 0);
	dd_memory_file_fixed(&memory, floppy, size);
	writer = dd_memory_file_writer(&memory);
	memset(&b, 0, sizeof b);
	b.arena = a;
	b.stamp = stamp;
	b.image = &writer;
	status = begin_volume(&b, 0, sectors, format->sectors_per_cluster, format->sectors_per_fat, format->root_entries,
	                      format->media, false, error);
	if (status != DD_OK)
	{
		return status;
	}
	b.info.drive = 'A';
	status = fill_volume(&b, files, label, error);
	if (status == DD_OK)
	{
		status = write_volume(&b, boot_sector, 2, format->sectors_per_track, 0x00, error);
	}
	if (status != DD_OK)
	{
		return status;
	}
	draft.sectors = sectors;
	draft.cylinders = format->tracks;
	draft.heads = 2;
	draft.sectors_per_track = format->sectors_per_track;
	draft.volumes.p = &b.info;
	draft.volumes.len = 1;
	return pack_report(&draft, pack, report, error);
}

dd_status dos_disk_build_floppy(uint32_t kilobytes, dd_view_u8 boot_sector, dos_view_disk_file files, dd_string label,
                                dos_disk_stamp stamp, dd_arena* scratch, dd_slice_u8 image, dd_pack* pack,
                                const dos_disk_report** report, dd_error* error)
{
	DOS_CHECK(scratch != NULL && pack != NULL && report != NULL);
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = build_floppy(scratch, kilobytes, boot_sector, files, label, stamp, image, pack, report,
	                                      error);
	dd_arena_restore(scratch, mark);
	return status;
}

static dd_status build_hard_disk(dd_arena* a, const dos_disk_layout* layout, dd_view_u8 master_boot,
                                 dd_view_u8 boot_sector, dos_view_disk_file files, dd_string label,
                                 dos_disk_stamp stamp, const dd_file_writer* image, dd_pack* pack,
                                 const dos_disk_report** report, dd_error* error)
{
	const uint32_t sectors_per_track = DOS_DISK_HARD_SECTORS_PER_TRACK;
	const uint32_t heads = layout->heads != 0 ? layout->heads : (layout->megabytes <= 504 ? 16 : 255);
	const uint64_t cylinder = (uint64_t)heads * sectors_per_track;
	const uint64_t cylinders = (uint64_t)layout->megabytes * 2048 / cylinder;
	const uint64_t total = cylinders * cylinder;
	// A partition is at least a cylinder, as FDISK makes it: smaller, no
	// partition would end on a cylinder after the track its table takes.
	const uint64_t largest = max_u64(min_u64((uint64_t)layout->partition_megabytes * 2048, largest_volume),
	                                 cylinder - sectors_per_track);
	static const uint8_t drive_prefix[] = {'D', 'R', 'I', 'V', 'E', ' '};
	uint8_t master_storage[DOS_DISK_SECTOR_SIZE];
	uint8_t extended_storage[DOS_DISK_SECTOR_SIZE];
	const dd_slice_u8 master = dos_slice_u8_make(master_storage, sizeof master_storage);
	const dd_slice_u8 extended = dos_slice_u8_make(extended_storage, sizeof extended_storage);
	draft_volume* volumes;
	draft_report draft;
	builder b;
	size_t count = 0;
	uint64_t start = 0;
	uint64_t end;
	uint64_t extended_start = 0;
	dd_status status;
	uint32_t n;

	if (heads > 255)
	{
		return fail_text(error, DD_INVALID_ARGUMENT, "heads must be 1 to 255");
	}
	if (cylinders < 2)
	{
		return fail_text(error, DD_INVALID_ARGUMENT, "the disk is too small");
	}
	if (total > UINT64_C(0xffffffff))
	{
		return fail_text(error, DD_TOO_LARGE, "the disk is too big: a partition table reaches 2 TB");
	}
	status = image->resize(image->ctx, total * DOS_DISK_SECTOR_SIZE);
	if (status != DD_OK)
	{
		return fail_text(error, status, "cannot size the image");
	}
	volumes = dd_arena_array(a, DOS_DISK_HARD_VOLUMES, sizeof(draft_volume), 8);
	if (volumes == NULL)
	{
		return out_of_memory(error);
	}

	dos_slice_u8_copy(master, dos_view_u8_sub(master_boot, 0, master.len));
	dos_slice_u8_fill(dos_slice_u8_sub(master, 0x1be, 64), 0);
	put8(master, 510, 0x55);
	put8(master, 511, 0xaa);
	dos_slice_u8_fill(extended, 0);
	memset(&b, 0, sizeof b);
	b.arena = a;
	b.stamp = stamp;
	b.image = image;

	// Volume n takes [start, end): the sector with its partition table - the
	// MBR for C:, an EBR for a logical drive - the rest of that track, then
	// the volume, to a cylinder boundary.
	end = min_u64((sectors_per_track + largest) / cylinder * cylinder, total);
	for (n = 0; n < DOS_DISK_HARD_VOLUMES && end > start + sectors_per_track; ++n)
	{
		const uint64_t size = end - start - sectors_per_track;
		const uint64_t next_end = min_u64((end + sectors_per_track + largest) / cylinder * cylinder, total);
		const uint8_t type = partition_type(size, layout->lba_types);
		uint8_t drive_label[7];
		dd_string volume_label = label;
		dos_view_disk_file volume_files = files;
		if (n == 1)
		{
			extended_start = start;
			put_partition(dos_slice_u8_sub(master, 0x1ce, 16), false, (uint8_t)(layout->lba_types ? 0x0f : 0x05), start,
			              start, total - start, heads, sectors_per_track);
		}
		if (n > 0)
		{
			dos_slice_u8_fill(extended, 0);
			put8(extended, 510, 0x55);
			put8(extended, 511, 0xaa);
			// The link to the next EBR, which starts relative to the extended partition.
			if (next_end > end + sectors_per_track && n + 1 < DOS_DISK_HARD_VOLUMES)
			{
				put_partition(dos_slice_u8_sub(extended, 0x1ce, 16), false, 0x05, end, end - extended_start,
				              next_end - end, heads, sectors_per_track);
			}
		}
		put_partition(dos_slice_u8_sub(n == 0 ? master : extended, 0x1be, 16), n == 0, type, start + sectors_per_track,
		              sectors_per_track, size, heads, sectors_per_track);
		if (n > 0)
		{
			status = image_write(image, start * DOS_DISK_SECTOR_SIZE, dd_slice_u8_view(extended));
			if (status != DD_OK)
			{
				return fail_number(error, status, "cannot write the partition table at sector ", start, "");
			}
		}

		status = begin_hard_disk_volume(&b, start + sectors_per_track, size, error);
		if (status != DD_OK)
		{
			return status;
		}
		b.info.type = type;
		b.info.drive = (uint8_t)('C' + n);
		if (n != 0)
		{
			memcpy(drive_label, drive_prefix, sizeof drive_prefix);
			drive_label[sizeof drive_prefix] = (uint8_t)('C' + n);
			volume_label = dos_string_make(drive_label, sizeof drive_label);
			volume_files.p = NULL;
			volume_files.len = 0;
		}
		status = fill_volume(&b, volume_files, volume_label, error);
		if (status == DD_OK)
		{
			status = write_volume(&b, boot_sector, heads, sectors_per_track, 0x80, error);
		}
		if (status != DD_OK)
		{
			return status;
		}
		volumes[count++] = b.info;
		start = end;
		end = next_end;
	}
	status = image_write(image, 0, dd_slice_u8_view(master));
	if (status != DD_OK)
	{
		return fail_text(error, status, "cannot write the master boot record");
	}

	draft.sectors = total;
	draft.cylinders = (uint32_t)cylinders;
	draft.heads = heads;
	draft.sectors_per_track = sectors_per_track;
	draft.volumes.p = volumes;
	draft.volumes.len = count;
	return pack_report(&draft, pack, report, error);
}

dd_status dos_disk_build_hard_disk(const dos_disk_layout* layout, dd_view_u8 master_boot, dd_view_u8 boot_sector,
                                   dos_view_disk_file files, dd_string label, dos_disk_stamp stamp, dd_arena* scratch,
                                   const dd_file_writer* image, dd_pack* pack, const dos_disk_report** report,
                                   dd_error* error)
{
	DOS_CHECK(layout != NULL && scratch != NULL && pack != NULL && report != NULL);
	DOS_CHECK(image != NULL && image->write_at != NULL && image->resize != NULL);
	if (master_boot.len < DOS_DISK_SECTOR_SIZE)
	{
		return fail_text(error, DD_INVALID_ARGUMENT, "the master boot record is 512 bytes");
	}
	if (boot_sector.len < DOS_DISK_SECTOR_SIZE)
	{
		return fail_text(error, DD_INVALID_ARGUMENT, "the boot sector is 512 bytes");
	}
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = build_hard_disk(scratch, layout, master_boot, boot_sector, files, label, stamp, image,
	                                         pack, report, error);
	dd_arena_restore(scratch, mark);
	return status;
}

/* What a boot sector's parameter block says about a volume that starts at sector start and has limit sectors, 0 when
   nothing bounds it: false for one that is not a FAT12 or FAT16 volume's, that holds nothing, or whose FATs and root
   directory do not fit in it. A parameter block can claim more sectors than its partition has; the clusters past the
   partition's end are not the volume's, and are left out so nothing reads the next partition through them. */
static bool parse_boot_sector(dd_view_u8 boot, uint64_t start, uint64_t limit, fat_layout* f)
{
	dd_reader r = dd_reader_make(boot);
	dd_read_seek(&r, 11);
	const uint32_t bytes_per_sector = dd_read_u16le(&r);
	const uint32_t sectors_per_cluster = dd_read_u8(&r);
	const uint32_t reserved = dd_read_u16le(&r);
	const uint32_t fats = dd_read_u8(&r);
	const uint32_t root_entries = dd_read_u16le(&r);
	const uint32_t small_sectors = dd_read_u16le(&r);
	const uint32_t media = dd_read_u8(&r);
	const uint32_t sectors_per_fat = dd_read_u16le(&r);
	dd_read_skip(&r, 8); /* sectors a track, heads and hidden sectors */
	const uint32_t large_sectors = dd_read_u32le(&r);
	if (r.failed)
	{
		return false;
	}
	const uint64_t claimed = small_sectors != 0 ? small_sectors : large_sectors;
	uint64_t data;
	if (bytes_per_sector != DOS_DISK_SECTOR_SIZE || sectors_per_cluster == 0 ||
	    (sectors_per_cluster & (sectors_per_cluster - 1)) != 0 || reserved == 0 || fats == 0 || fats > 2 ||
	    root_entries == 0 || sectors_per_fat == 0 || media < 0xf0)
	{
		return false;
	}
	data = reserved + (uint64_t)fats * sectors_per_fat +
	       (root_entries * 32 + DOS_DISK_SECTOR_SIZE - 1) / DOS_DISK_SECTOR_SIZE;
	if (claimed <= data)
	{
		return false;
	}
	/* The FAT's type is the parameter block's to say, whatever fits. */
	const uint64_t claimed_clusters = (claimed - data) / sectors_per_cluster;
	if (claimed_clusters == 0 || claimed_clusters >= 65525)
	{
		return false; /* FAT32 starts here */
	}
	const uint64_t sectors = limit != 0 && claimed > limit ? limit : claimed;
	if (sectors <= data)
	{
		return false;
	}
	const uint64_t clusters = (sectors - data) / sectors_per_cluster;
	if (clusters == 0)
	{
		return false;
	}
	f->sectors = sectors;
	f->sectors_per_cluster = sectors_per_cluster;
	f->sectors_per_fat = sectors_per_fat;
	f->root_entries = root_entries;
	f->fat_start = start + reserved;
	f->root_start = f->fat_start + (uint64_t)fats * sectors_per_fat;
	f->data_start = start + data;
	f->clusters = (uint32_t)clusters;
	f->fat16 = claimed_clusters >= 4085;
	return true;
}

/* The most clusters a directory can need: DOS stops one at 65536 entries. */
static uint32_t directory_clusters(const fat_layout* f)
{
	const uint64_t cluster_bytes = (uint64_t)f->sectors_per_cluster * DOS_DISK_SECTOR_SIZE;
	return (uint32_t)((UINT64_C(65536) * 32 + cluster_bytes - 1) / cluster_bytes);
}

/* A cluster's FAT entry; one past the end of the FAT reads as the end of a chain. */
static uint32_t fat_entry(const fat_layout* f, dd_view_u8 fat, uint32_t cluster)
{
	dd_reader r = dd_reader_make(fat);
	dd_read_seek(&r, f->fat16 ? (size_t)cluster * 2 : (size_t)cluster + cluster / 2);
	const uint32_t value = dd_read_u16le(&r);
	if (r.failed)
	{
		return f->fat16 ? 0xffffu : 0xfffu;
	}
	if (f->fat16)
	{
		return value;
	}
	return (cluster & 1) != 0 ? value >> 4 : value & 0xfff;
}

/* The data of a chain of clusters, no more than `most` of them, or of the root directory for cluster 0. An image can say
   anything, so a chain that leaves the volume or comes back to a cluster it has been through is broken. */
static dd_status read_chain(dd_arena* a, const dd_file_reader* image, const volume_io* io, uint32_t first,
                            uint32_t most, disk_list* data, dd_error* error)
{
	const fat_layout* f = &io->f;
	size_t cluster_bytes;
	uint32_t end_of_chain;
	uint32_t cluster;
	uint32_t count;
	data->count = 0;
	if (first == 0)
	{
		const size_t bytes = (size_t)f->root_entries * 32;
		uint8_t* root = disk_list_reserve(a, data, 1, bytes);
		if (root == NULL)
		{
			return out_of_memory(error);
		}
		const dd_status read = image_read(image, f->root_start * DOS_DISK_SECTOR_SIZE, dos_slice_u8_make(root, bytes));
		if (read != DD_OK)
		{
			return fail_text(error, read, "cannot read the root directory");
		}
		return DD_OK;
	}
	cluster_bytes = (size_t)f->sectors_per_cluster * DOS_DISK_SECTOR_SIZE;
	end_of_chain = f->fat16 ? 0xfff8u : 0xff8u;
	dos_slice_u8_fill(io->seen, 0);
	for (cluster = first, count = 0; cluster < end_of_chain && count < most;
	     cluster = fat_entry(f, io->fat, cluster), ++count)
	{
		uint8_t* at;
		uint64_t sector;
		if (cluster < 2 || cluster >= f->clusters + 2 || flag_set(io->seen, cluster))
		{
			return fail_number(error, DD_MALFORMED, "a broken cluster chain at cluster ", cluster, "");
		}
		put8(io->seen, cluster, 1);
		at = disk_list_reserve(a, data, 1, cluster_bytes);
		if (at == NULL)
		{
			return out_of_memory(error);
		}
		sector = f->data_start + (uint64_t)(cluster - 2) * f->sectors_per_cluster;
		const dd_status read = image_read(image, sector * DOS_DISK_SECTOR_SIZE, dos_slice_u8_make(at, cluster_bytes));
		if (read != DD_OK)
		{
			return fail_number(error, read, "cannot read cluster ", cluster, "");
		}
	}
	return DD_OK;
}

/* A volume of limit sectors from start, 0 when nothing bounds it, with its FAT read. */
static dd_status open_volume(dd_arena* a, const dd_file_reader* image, uint64_t start, uint64_t limit, volume_io* io,
                             dd_error* error)
{
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	dd_status read;
	memset(io, 0, sizeof *io);
	read = image_read(image, start * DOS_DISK_SECTOR_SIZE, dos_slice_u8_make(boot, sizeof boot));
	if (read != DD_OK)
	{
		return fail_text(error, read, "cannot read the boot sector");
	}
	if (!parse_boot_sector(dos_view_u8_make(boot, sizeof boot), start, limit, &io->f))
	{
		return fail_text(error, DD_MALFORMED, "not a FAT12 or FAT16 volume");
	}
	const dd_slice_u8 fat = dd_arena_bytes(a, (size_t)io->f.sectors_per_fat * DOS_DISK_SECTOR_SIZE);
	if (fat.p == NULL)
	{
		return out_of_memory(error);
	}
	read = image_read(image, io->f.fat_start * DOS_DISK_SECTOR_SIZE, fat);
	if (read != DD_OK)
	{
		return fail_text(error, read, "cannot read the FAT");
	}
	io->fat = dd_slice_u8_view(fat);
	io->seen = dd_arena_bytes(a, (size_t)io->f.clusters + 2);
	if (io->seen.p == NULL)
	{
		return out_of_memory(error);
	}
	return DD_OK;
}

/* The label a directory entry or a boot sector holds: its 11 bytes, trimmed. */
static void set_label(draft_volume* volume, dd_view_u8 text)
{
	const dd_view_u8 label = dos_view_u8_sub(text, 0, sizeof volume->label);
	memcpy(volume->label, label.p, label.len);
	volume->label_len = (uint8_t)trimmed_length(label);
}

/* Fills in what the boot sector, the FAT and the root directory say. A volume that does not read as FAT is left as it
   is: only running out of memory is an error. */
static dd_status describe_volume(dd_arena* a, const dd_file_reader* image, draft_volume* volume)
{
	volume_io io;
	disk_list root = {NULL, 0, 0};
	uint8_t boot[DOS_DISK_SECTOR_SIZE];
	uint32_t cluster;
	dd_status status = open_volume(a, image, volume->start, volume->sectors, &io, NULL);
	if (status == DD_NO_MEMORY)
	{
		return status;
	}
	if (status != DD_OK)
	{
		return DD_OK;
	}
	status = read_chain(a, image, &io, 0, 0, &root, NULL);
	if (status == DD_NO_MEMORY)
	{
		return status;
	}
	if (status != DD_OK)
	{
		return DD_OK;
	}
	volume->formatted = 1;
	volume->fat16 = io.f.fat16;
	volume->sectors_per_cluster = io.f.sectors_per_cluster;
	volume->clusters = io.f.clusters;
	volume->free_clusters = 0;
	for (cluster = 2; cluster < io.f.clusters + 2; ++cluster)
	{
		if (fat_entry(&io.f, io.fat, cluster) == 0)
		{
			++volume->free_clusters;
		}
	}
	/* The label is the root directory's entry for it, else the boot sector's. */
	dd_reader entries = dd_reader_make(list_bytes(&root));
	disk_entry e = {0};
	while (next_entry(&entries, &e))
	{
		if (e.name[0] != 0xe5 && e.attributes != 0x0f && (e.attributes & 0x08) != 0)
		{
			set_label(volume, dos_view_u8_make(e.name, sizeof e.name));
			return DD_OK;
		}
	}
	const dd_slice_u8 read = dos_slice_u8_make(boot, sizeof boot);
	if (image_read(image, volume->start * DOS_DISK_SECTOR_SIZE, read) == DD_OK)
	{
		dd_reader r = dd_reader_make(dd_slice_u8_view(read));
		dd_read_seek(&r, 38);
		const uint8_t signature = dd_read_u8(&r); /* 29h: the serial number, label and file system type follow */
		dd_read_skip(&r, 4);
		const dd_view_u8 label = dd_read_bytes(&r, sizeof volume->label);
		if (!r.failed && signature == 0x29)
		{
			set_label(volume, label);
		}
	}
	if (volume->label_len == 7 && memcmp(volume->label, "NO NAME", 7) == 0)
	{
		volume->label_len = 0;
	}
	return DD_OK;
}

/* A partition's volume, appended to volumes and described. Its slot is reserved before the description takes scratch,
   so giving that scratch back leaves the slot in place. */
static dd_status add_partition(dd_arena* a, const dd_file_reader* image, uint8_t type, uint64_t start, uint64_t sectors,
                               disk_list* volumes, dd_error* error)
{
	draft_volume* volume = (draft_volume*)disk_list_reserve(a, volumes, sizeof(draft_volume), 1);
	dd_arena_mark mark;
	dd_status status;
	if (volume == NULL)
	{
		return out_of_memory(error);
	}
	memset(volume, 0, sizeof *volume);
	volume->start = start;
	volume->sectors = sectors;
	volume->type = type;
	mark = dd_arena_save(a);
	status = describe_volume(a, image, volume);
	dd_arena_restore(a, mark);
	if (status == DD_NO_MEMORY)
	{
		return out_of_memory(error);
	}
	return DD_OK;
}

static bool is_dos_type(uint8_t type)
{
	return type == 0x01 || type == 0x04 || type == 0x06 || type == 0x0e;
}

/* The partition table of a master or an extended boot record: false for a sector that does not end in 55h AAh. */
static bool read_partition_table(dd_view_u8 sector, partition_table* table)
{
	dd_reader r = dd_reader_make(sector);
	dd_read_seek(&r, 0x1be);
	for (size_t i = 0; i < sizeof table->entries / sizeof table->entries[0]; ++i)
	{
		partition_entry* e = &table->entries[i];
		dd_read_skip(&r, 4); /* the active flag and the first sector's CHS address */
		e->type = dd_read_u8(&r);
		dd_read_skip(&r, 3); /* the last sector's CHS address */
		e->start = dd_read_u32le(&r);
		e->sectors = dd_read_u32le(&r);
	}
	const uint16_t signature = dd_read_u16le(&r);
	return !r.failed && signature == 0xaa55;
}

static dd_status read_partitions(dd_arena* a, const dd_file_reader* image, dd_view_u8 first, disk_list* volumes,
                                 dd_error* error)
{
	uint64_t extended = 0;
	size_t primaries;
	size_t i;
	uint64_t table_start;
	uint32_t links;
	dd_status status;
	partition_table table;
	if (!read_partition_table(first, &table))
	{
		return fail_text(error, DD_MALFORMED, "neither a boot sector nor a partition table");
	}
	for (i = 0; i < sizeof table.entries / sizeof table.entries[0]; ++i)
	{
		const partition_entry* entry = &table.entries[i];
		if (entry->type == 0 || entry->sectors == 0)
		{
			continue;
		}
		if (entry->type == 0x05 || entry->type == 0x0f)
		{
			if (extended == 0)
			{
				extended = entry->start;
			}
			continue;
		}
		status = add_partition(a, image, entry->type, entry->start, entry->sectors, volumes, error);
		if (status != DD_OK)
		{
			return status;
		}
	}
	primaries = volumes->count;
	// Each EBR's first entry is a logical drive, starting relative to that
	// EBR; its second links the next EBR, relative to the extended partition.
	// A link that does not lead further on ends the chain, as it does for DOS.
	for (table_start = extended, links = 0; table_start != 0 && links < DOS_DISK_EXTENDED_LINKS; ++links)
	{
		uint8_t sector[DOS_DISK_SECTOR_SIZE];
		const dd_slice_u8 read = dos_slice_u8_make(sector, sizeof sector);
		partition_table link;
		if (image_read(image, table_start * DOS_DISK_SECTOR_SIZE, read) != DD_OK ||
		    !read_partition_table(dd_slice_u8_view(read), &link))
		{
			return fail_number(error, DD_MALFORMED, "a broken extended partition at sector ", table_start, "");
		}
		const partition_entry* logical = &link.entries[0];
		if (logical->type != 0 && logical->sectors != 0)
		{
			status = add_partition(a, image, logical->type, table_start + logical->start, logical->sectors, volumes,
			                       error);
			if (status != DD_OK)
			{
				return status;
			}
		}
		const partition_entry* next = &link.entries[1];
		const uint64_t following = extended + next->start;
		const bool chained = (next->type == 0x05 || next->type == 0x0f) && next->sectors != 0 &&
		                     following > table_start;
		table_start = chained ? following : 0;
	}

	// DOS uses one primary partition a disk, the first of a DOS type, and
	// every logical drive of one, whether it is formatted or not.
	{
		uint8_t letter = 'C';
		for (i = 0; i < volumes->count && letter <= 'Z'; ++i)
		{
			draft_volume* volume = volume_at(volumes, i);
			if (!is_dos_type(volume->type) || (i < primaries && letter != 'C'))
			{
				continue;
			}
			volume->drive = letter++;
		}
	}
	return DD_OK;
}

static dd_status read_volumes(dd_arena* a, const dd_file_reader* image, dd_pack* pack, const dos_disk_volumes** out,
                              dd_error* error)
{
	uint8_t first[DOS_DISK_SECTOR_SIZE];
	disk_list volumes = {NULL, 0, 0};
	fat_layout f;
	draft_volume_list list;
	const dd_slice_u8 read = dos_slice_u8_make(first, sizeof first);
	dd_status status = image_read(image, 0, read);
	if (status != DD_OK)
	{
		return fail_text(error, status, "cannot read the first sector");
	}
	const dd_view_u8 sector = dd_slice_u8_view(read);
	memset(&f, 0, sizeof f);
	/* A boot sector starts with a jump over its parameter block, which a master boot record's code does not. */
	dd_reader r = dd_reader_make(sector);
	const uint8_t jump = dd_read_u8(&r);
	if (!r.failed && (jump == 0xeb || jump == 0xe9) && parse_boot_sector(sector, 0, 0, &f))
	{
		status = add_partition(a, image, 0, 0, f.sectors, &volumes, error);
		if (status != DD_OK)
		{
			return status;
		}
		volume_at(&volumes, 0)->drive = 'A';
	}
	else
	{
		status = read_partitions(a, image, sector, &volumes, error);
		if (status != DD_OK)
		{
			return status;
		}
	}
	list.p = (const draft_volume*)volumes.p;
	list.len = volumes.count;
	return pack_volumes(&list, pack, out, error);
}

dd_status dos_disk_read_volumes(const dd_file_reader* image, dd_arena* scratch, dd_pack* pack,
                                const dos_disk_volumes** out, dd_error* error)
{
	DOS_CHECK(image != NULL && scratch != NULL && pack != NULL && out != NULL);
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = read_volumes(scratch, image, pack, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

/* Starts listing a directory: its bytes are read into its frame, and its entries are walked from the start. */
static dd_status read_directory(lister* l, uint32_t first, dd_string path, listing_frame* frame, dd_error* error)
{
	frame->data.p = NULL;
	frame->data.count = 0;
	frame->data.cap = 0;
	frame->path = path;
	const dd_status status = read_chain(l->arena, l->image, l->io, first, directory_clusters(&l->io->f), &frame->data,
	                                    error);
	frame->entries = dd_reader_make(list_bytes(&frame->data));
	return status;
}

/* A directory and everything under it, a directory before what is in it. `listed` marks the directories done, so one
   that several entries point at - only a damaged or hostile image has such a thing - is listed once rather than once
   for every path to it. The directories still to walk are kept on a stack of frames, bounded by the directory depth. */
static dd_status list_tree(lister* l, dd_error* error)
{
	listing_frame frames[DOS_DISK_DIRECTORY_DEPTH + 1];
	size_t depth = 1;
	dd_status status = read_directory(l, 0, (dd_string)DD_STR(""), &frames[0], error);
	if (status != DD_OK)
	{
		return status;
	}
	while (depth > 0)
	{
		listing_frame* frame = &frames[depth - 1];
		disk_entry e = {0};
		if (!next_entry(&frame->entries, &e))
		{
			--depth;
			continue;
		}
		uint8_t text[12];
		const dd_string name = entry_name(&e, dos_slice_u8_make(text, sizeof text));
		if (!live_entry(&e) || dd_string_eq(name, (dd_string)DD_STR(".")) ||
		    dd_string_eq(name, (dd_string)DD_STR("..")))
		{
			continue;
		}
		const size_t path_len = frame->path.len + 1 + name.len;
		const dd_slice_u8 path = dd_slice_u8_make(dd_arena_alloc_uninit(l->arena, path_len, 1), path_len);
		if (path.p == NULL)
		{
			return out_of_memory(error);
		}
		dos_slice_u8_copy(path, dd_string_bytes(frame->path));
		put8(path, frame->path.len, '\\');
		dos_slice_u8_copy(dos_slice_u8_sub(path, frame->path.len + 1, name.len), dd_string_bytes(name));
		l->bytes += sizeof(dos_disk_entry) + path_len + 1;
		if (l->bytes > block_limit)
		{
			return fail_text(error, DD_TOO_LARGE, "the listing is too big for one result");
		}
		draft_entry* entry = (draft_entry*)disk_list_reserve(l->arena, &l->entries, sizeof(draft_entry), 1);
		if (entry == NULL)
		{
			return out_of_memory(error);
		}
		entry->path = dd_string_of_bytes(dd_slice_u8_view(path));
		entry->size = e.size;
		entry->attributes = e.attributes;
		entry->time = e.time;
		entry->date = e.date;
		const uint32_t cluster = e.cluster;
		if ((e.attributes & 0x10) == 0 || cluster < 2 || cluster >= l->io->f.clusters + 2 ||
		    flag_set(l->listed, cluster))
		{
			continue;
		}
		put8(l->listed, cluster, 1);
		if (depth > DOS_DISK_DIRECTORY_DEPTH)
		{
			return fail_text(error, DD_LIMIT, "directories nested too deep");
		}
		status = read_directory(l, cluster, entry->path, &frames[depth], error);
		if (status != DD_OK)
		{
			return status;
		}
		++depth;
	}
	return DD_OK;
}

static dd_status list_volume(dd_arena* a, const dd_file_reader* image, uint64_t start, uint64_t limit, dd_pack* pack,
                             const dos_disk_listing** out, dd_error* error)
{
	volume_io io;
	lister l;
	draft_entry_list list;
	dd_status status = open_volume(a, image, start, limit, &io, error);
	if (status != DD_OK)
	{
		return status;
	}
	memset(&l, 0, sizeof l);
	l.arena = a;
	l.image = image;
	l.io = &io;
	l.listed = dd_arena_bytes(a, (size_t)io.f.clusters + 2);
	if (l.listed.p == NULL)
	{
		return out_of_memory(error);
	}
	status = list_tree(&l, error);
	if (status != DD_OK)
	{
		return status;
	}
	list.p = (const draft_entry*)l.entries.p;
	list.len = l.entries.count;
	return pack_listing(&list, pack, out, error);
}

dd_status dos_disk_list(const dd_file_reader* image, const dos_disk_volume* volume, dd_arena* scratch, dd_pack* pack,
                        const dos_disk_listing** out, dd_error* error)
{
	DOS_CHECK(image != NULL && volume != NULL && scratch != NULL && pack != NULL && out != NULL);
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = list_volume(scratch, image, volume->start, volume->sectors, pack, out, error);
	dd_arena_restore(scratch, mark);
	return status;
}

/* The next component of path from *at, which moves past it. False when no components are left. Components are split at
   \ and /, and an empty one is none. */
static bool next_component(dd_string path, size_t* at, dd_string* name)
{
	size_t start;
	while (*at < path.len && is_separator(path.p[*at]))
	{
		*at += 1;
	}
	if (*at == path.len)
	{
		return false;
	}
	start = *at;
	while (*at < path.len && !is_separator(path.p[*at]))
	{
		*at += 1;
	}
	*name = dos_string_sub(path, start, *at - start);
	return true;
}

static dd_status read_file(dd_arena* a, const dd_file_reader* image, uint64_t start, uint64_t limit, dd_string path,
                           dd_slice_u8 out, size_t* out_size, dd_error* error)
{
	volume_io io;
	dd_status status = open_volume(a, image, start, limit, &io, error);
	size_t count = 0;
	size_t at = 0;
	size_t index;
	uint32_t directory = 0;
	disk_list data = {NULL, 0, 0};
	dd_string name;
	if (status != DD_OK)
	{
		return status;
	}
	while (next_component(path, &at, &name))
	{
		++count;
	}
	if (count == 0)
	{
		return fail_text(error, DD_INVALID_ARGUMENT, "no file named");
	}
	at = 0;
	for (index = 0; index < count; ++index)
	{
		const bool last = index + 1 == count;
		uint8_t wanted[11];
		disk_list listing = {NULL, 0, 0};
		(void)next_component(path, &at, &name);
		dos_disk_name_83(name, dos_slice_u8_make(wanted, sizeof wanted));
		status = read_chain(a, image, &io, directory, directory_clusters(&io.f), &listing, error);
		if (status != DD_OK)
		{
			return status;
		}
		dd_reader entries = dd_reader_make(list_bytes(&listing));
		disk_entry found = {0};
		bool matched = false;
		while (!matched && next_entry(&entries, &found))
		{
			matched = live_entry(&found) && name_matches(dos_view_u8_make(wanted, sizeof wanted), &found);
		}
		if (!matched)
		{
			return fail_name(error, DD_NOT_FOUND, "", path, " not found");
		}
		const bool is_directory = (found.attributes & 0x10) != 0;
		if (!last)
		{
			directory = found.cluster;
			if (!is_directory || directory < 2)
			{
				return fail_name(error, DD_NOT_DIRECTORY, "", name, " is not a directory");
			}
			continue;
		}
		if (is_directory)
		{
			return fail_name(error, DD_IS_DIRECTORY, "", path, " is a directory");
		}
		const uint32_t size = found.size;
		if (out.len < size)
		{
			*out_size = size;
			return fail_number(error, DD_TOO_SMALL, "the file is ", size, " bytes");
		}
		if (size != 0)
		{
			const uint64_t cluster_bytes = (uint64_t)io.f.sectors_per_cluster * DOS_DISK_SECTOR_SIZE;
			const uint32_t most = (uint32_t)((size + cluster_bytes - 1) / cluster_bytes);
			status = read_chain(a, image, &io, found.cluster, most, &data, error);
			if (status != DD_OK)
			{
				return status;
			}
			dd_reader bytes = dd_reader_make(list_bytes(&data));
			const dd_view_u8 contents = dd_read_bytes(&bytes, size);
			if (bytes.failed)
			{
				return fail_name(error, DD_TRUNCATED, "", path, " is shorter than its directory entry says");
			}
			dos_slice_u8_copy(out, contents);
		}
		*out_size = size;
		break;
	}
	return DD_OK;
}

dd_status dos_disk_read_file(const dd_file_reader* image, const dos_disk_volume* volume, dd_string path,
                             dd_arena* scratch, dd_slice_u8 out, size_t* size, dd_error* error)
{
	DOS_CHECK(image != NULL && volume != NULL && scratch != NULL && size != NULL);
	const dd_arena_mark mark = dd_arena_save(scratch);
	const dd_status status = read_file(scratch, image, volume->start, volume->sectors, path, out, size, error);
	dd_arena_restore(scratch, mark);
	return status;
}
