/* libdos by Zac Walker
 *
 * Bootable DOS disk images: a FAT12 floppy, or a hard disk partitioned and formatted as DOS 4.0's FDISK and FORMAT
 * leave one - and reading either back. Platform independent like the emulator: nothing here opens a file. A caller
 * hands in the boot code and the files' bytes, and the image: a floppy is built into the caller's memory, a hard disk
 * through a dd_file_writer, and an image is read back through a dd_file_reader.
 *
 * What a call works out it drafts in the scratch arena it is given, which it restores before returning. A report, a
 * list of volumes and a listing are packed results (dd's docs/memory.md, "Results"): each one block, placed by the
 * dd_pack the caller passes - in its buffer when it fits, else from its allocator, freed with dd_block_free - holding
 * only fixed-width integers, refs and spans, read through the accessors below. A file's bytes go into the caller's
 * memory. A failure says why in the dd_error, when one is given, and leaves the outputs as they were. */

#ifndef LIBDOS_DISK_IMAGE_H
#define LIBDOS_DISK_IMAGE_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DOS_DISK_SECTOR_SIZE = 512
};

/* The magic and layout version of each packed result, for dd_block_check. */
enum
{
	DOS_DISK_REPORT_MAGIC = 0x50524b44,  /* "DKRP" */
	DOS_DISK_VOLUMES_MAGIC = 0x4c564b44, /* "DKVL" */
	DOS_DISK_LISTING_MAGIC = 0x534c4b44, /* "DKLS" */
	DOS_DISK_REPORT_VERSION = 2,
	DOS_DISK_VOLUMES_VERSION = 2,
	DOS_DISK_LISTING_VERSION = 2
};

/* A file for a volume's root directory. The name and the data are the caller's and need only last the call. */
typedef struct dos_disk_file
{
	dd_string name;  /* cut to 8.3; any directories in it are dropped */
	dd_view_u8 data; /* the file's bytes */
	bool system;     /* read-only, hidden and system, as IO.SYS and MSDOS.SYS are */
} dos_disk_file;

typedef struct dos_view_disk_file
{
	const dos_disk_file* p;
	size_t len;
} dos_view_disk_file;

/* The date and time every directory entry gets, and the volume serial number, to which each volume adds the sector it
   starts at so no two are the same. */
typedef struct dos_disk_stamp
{
	uint16_t date; /* DOS format: year - 1980, month and day */
	uint16_t time; /* hours, minutes and seconds / 2 */
	uint32_t serial;
} dos_disk_stamp;

/* A FAT volume, as a record of a packed result: its label is a ref into that result's block. Its partition type is 0 on
   a floppy. drive is the letter DOS 4.0 gives it (for example 'C'), or 0 for a partition DOS does not use. formatted
   says the boot sector is a FAT12 or FAT16 one, and the rest is unknown if it is not. */
typedef struct dos_disk_volume
{
	uint64_t start; /* the sector holding its boot sector */
	uint64_t sectors;
	uint32_t sectors_per_cluster;
	uint32_t clusters;
	uint32_t free_clusters;
	dd_ref label;
	uint8_t type;
	uint8_t drive;
	uint8_t formatted;
	uint8_t fat16;
} dos_disk_volume;

typedef struct dos_disk_volume_list
{
	const dos_disk_volume* p;
	size_t len;
} dos_disk_volume_list;

/* What a build made: the disk's geometry, its sectors and its volumes. */
typedef struct dos_disk_report
{
	dd_block block; /* the block's header, first */
	uint64_t sectors;
	uint32_t cylinders;
	uint32_t heads;
	uint32_t sectors_per_track;
	uint32_t reserved; /* zero */
	dd_span volumes;   /* dos_disk_volume records */
} dos_disk_report;

/* The volumes on an image: a floppy's one, or a hard disk's partitions - the primary ones in table order, then the
   extended partition's chain. */
typedef struct dos_disk_volumes
{
	dd_block block;
	dd_span volumes; /* dos_disk_volume records */
} dos_disk_volumes;

/* One file or directory on a volume. path is "\DOS\FORMAT.COM", in the listing's block. */
typedef struct dos_disk_entry
{
	dd_ref path;
	uint32_t size;
	uint16_t date;
	uint16_t time;
	uint8_t attributes;
	uint8_t reserved[3]; /* zero */
} dos_disk_entry;

typedef struct dos_disk_entry_list
{
	const dos_disk_entry* p;
	size_t len;
} dos_disk_entry_list;

/* Every file and directory on a formatted volume, a directory before what is in it. */
typedef struct dos_disk_listing
{
	dd_block block;
	dd_span entries; /* dos_disk_entry records */
} dos_disk_listing;

/* A hard disk in whole cylinders, behind FDISK's master boot record. */
typedef struct dos_disk_layout
{
	uint32_t megabytes;
	uint32_t partition_megabytes; /* the largest volume, capped where FAT16 stops: 2047 for the usual layout */
	uint32_t heads;               /* 0 for 16 up to 504 MB and 255 above; 63 sectors a track either way */
	bool lba_types;               /* partition types 0Eh and 0Fh rather than 06h and 05h */
} dos_disk_layout;

/* The records of a result's list, checked against its block: valid as long as the block is. */
dos_disk_volume_list dos_disk_report_volumes(const dos_disk_report* r);
dos_disk_volume_list dos_disk_volumes_list(const dos_disk_volumes* v);
dos_disk_entry_list dos_disk_listing_entries(const dos_disk_listing* l);

/* A volume's label or a listing's path, in the block they are in; empty unless they lie inside it. */
dd_string dos_disk_volume_label(const dd_block* block, const dos_disk_volume* volume);
dd_string dos_disk_entry_path(const dos_disk_listing* l, const dos_disk_entry* entry);

/* The bytes of the floppy image of kilobytes - 360 or 1440 - that dos_disk_build_floppy writes; 0 for any other. */
size_t dos_disk_floppy_size(uint32_t kilobytes);

/* A floppy of 360 or 1440 KB, built whole into the first dos_disk_floppy_size(kilobytes) bytes of image. boot_sector is
   the 512 bytes of the boot record, whose parameter block is rewritten for the format. The files go into the root
   directory in order, the label after the system files that lead the list: the boot record loads the first two
   entries. The report is placed by pack into *report. DD_INVALID_ARGUMENT for another size or a short boot sector,
   DD_TOO_SMALL when image is shorter than the floppy, DD_LIMIT when the files do not fit, DD_EXISTS when file names
   collide after DOS 8.3 conversion; on failure image may hold part of the floppy. */
dd_status dos_disk_build_floppy(uint32_t kilobytes, dd_view_u8 boot_sector, dos_view_disk_file files, dd_string label,
                                dos_disk_stamp stamp, dd_arena* scratch, dd_slice_u8 image, dd_pack* pack,
                                const dos_disk_report** report, dd_error* error);

/* A hard disk in whole cylinders, behind FDISK's master_boot record (DOS_DISK_SECTOR_SIZE bytes): C:, the primary
   partition, holds the files under label as a floppy does, and logical drives labelled DRIVE D, DRIVE E and so on fill
   the rest of the disk in an extended partition, up to Z:. Partitions start and end on a cylinder as FDISK makes them,
   and each volume is laid out as FORMAT lays one out. The image is sized first with the writer's resize, which it must
   have, and then given only the sectors that hold something, so a multi-gigabyte disk can be a sparse file. The report
   is placed by pack into *report. DD_EXISTS for a DOS 8.3 name collision. A writer failure keeps its status.
   On failure the writer may already hold part of the image. */
dd_status dos_disk_build_hard_disk(const dos_disk_layout* layout, dd_view_u8 master_boot, dd_view_u8 boot_sector,
                                   dos_view_disk_file files, dd_string label, dos_disk_stamp stamp, dd_arena* scratch,
                                   const dd_file_writer* image, dd_pack* pack, const dos_disk_report** report,
                                   dd_error* error);

/* The volumes on an image: a floppy's one, or a hard disk's partitions - the primary ones in table order, then the
   extended partition's chain. Each has the letter DOS 4.0 would give it: a floppy's is A:, and on a hard disk C: is the
   first primary partition of a DOS type (01h, 04h, 06h or 0Eh) and the logical drives of a DOS type follow, formatted or
   not. Placed by pack into *out. */
dd_status dos_disk_read_volumes(const dd_file_reader* image, dd_arena* scratch, dd_pack* pack,
                                const dos_disk_volumes** out, dd_error* error);

/* Every file and directory on a formatted volume, placed by pack into *out. */
dd_status dos_disk_list(const dd_file_reader* image, const dos_disk_volume* volume, dd_arena* scratch, dd_pack* pack,
                        const dos_disk_listing** out, dd_error* error);

/* A file's bytes, by its path on the volume - "\COMMAND.COM" or "DOS/FORMAT.COM" - into the start of out, and their
   number in *size. DD_TOO_SMALL, with nothing written and *size the file's size, when out cannot hold it; DD_NOT_FOUND,
   DD_NOT_DIRECTORY or DD_IS_DIRECTORY for a path that does not lead to a file. */
dd_status dos_disk_read_file(const dd_file_reader* image, const dos_disk_volume* volume, dd_string path,
                             dd_arena* scratch, dd_slice_u8 out, size_t* size, dd_error* error);

/* The 11 bytes a directory entry names a file with, written to out (at least 11 bytes): up to eight of its name and
   three of its extension, upper case and padded with spaces. */
void dos_disk_name_83(dd_string name, dd_slice_u8 out);

#ifdef __cplusplus
}
#endif

#endif
