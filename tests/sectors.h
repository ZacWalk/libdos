/* libdos by Zac Walker
 *
 * A disk image in memory that holds only the sectors written, the rest reading as zeros, so a test disk can be
 * gigabytes: a dd_file_reader and dd_file_writer over a table of the sectors, from the allocator it is given. A resize
 * starts it over, empty, at its new length. */

#ifndef DOS_TEST_SECTORS_H
#define DOS_TEST_SECTORS_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct dos_test_sector dos_test_sector;

/* The slots of the table: open addressing, as many as a power of two. */
typedef struct dos_test_sector_table
{
	dos_test_sector* p;
	size_t len;
} dos_test_sector_table;

typedef struct dos_test_sectors
{
	const dd_allocator* alloc;
	uint64_t length;
	dos_test_sector_table slots;
	size_t count;
	dd_arena data; /* the sectors' bytes */
} dos_test_sectors;

/* An empty image of no length, taking its memory from alloc. */
void dos_test_sectors_init(dos_test_sectors* s, const dd_allocator* alloc);

/* Gives back everything the image holds. */
void dos_test_sectors_free(dos_test_sectors* s);

/* The image as a reader and a writer: their ctx is s, which must not move while they are used. */
dd_file_reader dos_test_sectors_reader(dos_test_sectors* s);
dd_file_writer dos_test_sectors_writer(dos_test_sectors* s);

/* Sector number's bytes, into out, DOS_DISK_SECTOR_SIZE of them. */
void dos_test_sectors_read(const dos_test_sectors* s, uint64_t number, dd_slice_u8 out);

/* Writes bytes at offset, as the writer does. */
dd_status dos_test_sectors_write(dos_test_sectors* s, uint64_t offset, dd_view_u8 bytes);

#endif
