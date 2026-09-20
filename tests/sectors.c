/* libdos by Zac Walker
 *
 * See sectors.h. */

#include "sectors.h"

#include "libdos/disk-image.h"

#include <string.h>

struct dos_test_sector
{
	uint64_t number;
	uint8_t* data; /* DOS_DISK_SECTOR_SIZE bytes; null in an empty slot */
};

static size_t slot_of(uint64_t number, size_t capacity)
{
	const uint64_t mixed = number * UINT64_C(0x9e3779b97f4a7c15);
	return (size_t)(mixed >> 32) & (capacity - 1);
}

static const dos_test_sector* find(const dos_test_sectors* s, uint64_t number)
{
	const dos_test_sector_table table = s->slots;
	if (table.len == 0)
	{
		return NULL;
	}
	size_t at = slot_of(number, table.len);
	for (size_t probe = 0; probe < table.len; ++probe)
	{
		const dos_test_sector* slot = &table.p[at];
		if (slot->data == NULL)
		{
			return NULL;
		}
		if (slot->number == number)
		{
			return slot;
		}
		at = (at + 1) & (table.len - 1);
	}
	return NULL;
}

/* Puts a sector in the table, which has a free slot. */
static void place(dos_test_sector_table table, dos_test_sector sector)
{
	size_t at = slot_of(sector.number, table.len);
	while (table.p[at].data != NULL)
	{
		at = (at + 1) & (table.len - 1);
	}
	table.p[at] = sector;
}

/* Twice the slots, the table never more than half full. */
static bool grow(dos_test_sectors* s)
{
	const size_t capacity = s->slots.len == 0 ? 1024 : s->slots.len * 2;
	size_t bytes = 0;
	if (!dd_mul_size(capacity, sizeof(dos_test_sector), &bytes))
	{
		return false;
	}
	dos_test_sector_table table = {(dos_test_sector*)dd_alloc(s->alloc, bytes), capacity};
	if (table.p == NULL)
	{
		return false;
	}
	memset(table.p, 0, bytes);
	for (size_t i = 0; i < s->slots.len; ++i)
	{
		if (s->slots.p[i].data != NULL)
		{
			place(table, s->slots.p[i]);
		}
	}
	dd_free(s->alloc, s->slots.p, s->slots.len * sizeof(dos_test_sector));
	s->slots = table;
	return true;
}

/* The bytes of sector number, made zero when it is new; null when the allocator refuses. */
static uint8_t* sector_to_write(dos_test_sectors* s, uint64_t number)
{
	const dos_test_sector* found = find(s, number);
	if (found != NULL)
	{
		return found->data;
	}
	if ((s->count + 1) * 2 > s->slots.len && !grow(s))
	{
		return NULL;
	}
	uint8_t* data = (uint8_t*)dd_arena_alloc(&s->data, DOS_DISK_SECTOR_SIZE, 8);
	if (data == NULL)
	{
		return NULL;
	}
	dos_test_sector sector;
	sector.number = number;
	sector.data = data;
	place(s->slots, sector);
	++s->count;
	return data;
}

static bool all_zero(dd_view_u8 bytes)
{
	for (size_t i = 0; i < bytes.len; ++i)
	{
		if (bytes.p[i] != 0)
		{
			return false;
		}
	}
	return true;
}

static void reset(dos_test_sectors* s)
{
	dd_arena_free(&s->data);
	dd_free(s->alloc, s->slots.p, s->slots.len * sizeof(dos_test_sector));
	s->slots.p = NULL;
	s->slots.len = 0;
	s->count = 0;
}

void dos_test_sectors_init(dos_test_sectors* s, const dd_allocator* alloc)
{
	memset(s, 0, sizeof *s);
	s->alloc = alloc;
	dd_arena_init_growable(&s->data, alloc, 0);
}

void dos_test_sectors_free(dos_test_sectors* s)
{
	reset(s);
	s->length = 0;
}

dd_status dos_test_sectors_write(dos_test_sectors* s, uint64_t offset, dd_view_u8 bytes)
{
	const uint64_t end = offset + (uint64_t)bytes.len;
	if (end < offset)
	{
		return DD_TOO_LARGE;
	}
	if (end > s->length)
	{
		s->length = end;
	}
	size_t done = 0;
	while (done < bytes.len)
	{
		const uint64_t at = offset + done;
		const size_t within = (size_t)(at % DOS_DISK_SECTOR_SIZE);
		const size_t room = DOS_DISK_SECTOR_SIZE - within;
		const size_t part = bytes.len - done < room ? bytes.len - done : room;
		const uint64_t number = at / DOS_DISK_SECTOR_SIZE;
		/* A sector never written reads as zeros already, so zeros are not kept for it. */
		if (find(s, number) != NULL || !all_zero(dd_view_u8_make(bytes.p + done, part)))
		{
			uint8_t* data = sector_to_write(s, number);
			if (data == NULL)
			{
				return DD_NO_MEMORY;
			}
			memcpy(data + within, bytes.p + done, part);
		}
		done += part;
	}
	return DD_OK;
}

void dos_test_sectors_read(const dos_test_sectors* s, uint64_t number, dd_slice_u8 out)
{
	const dos_test_sector* found = find(s, number);
	const size_t n = out.len < DOS_DISK_SECTOR_SIZE ? out.len : DOS_DISK_SECTOR_SIZE;
	if (n == 0)
	{
		return;
	}
	if (found != NULL)
	{
		memcpy(out.p, found->data, n);
	}
	else
	{
		memset(out.p, 0, n);
	}
}

static uint64_t sectors_size(void* ctx)
{
	return ((const dos_test_sectors*)ctx)->length;
}

static dd_status sectors_read_at(void* ctx, uint64_t offset, dd_slice_u8 out, size_t* got)
{
	const dos_test_sectors* s = (const dos_test_sectors*)ctx;
	size_t n = 0;
	if (offset < s->length)
	{
		const uint64_t left = s->length - offset;
		n = left < (uint64_t)out.len ? (size_t)left : out.len;
	}
	size_t done = 0;
	while (done < n)
	{
		const uint64_t at = offset + done;
		const size_t within = (size_t)(at % DOS_DISK_SECTOR_SIZE);
		const size_t room = DOS_DISK_SECTOR_SIZE - within;
		const size_t part = n - done < room ? n - done : room;
		const dos_test_sector* found = find(s, at / DOS_DISK_SECTOR_SIZE);
		if (found != NULL)
		{
			memcpy(out.p + done, found->data + within, part);
		}
		else
		{
			memset(out.p + done, 0, part);
		}
		done += part;
	}
	*got = n;
	return DD_OK;
}

static dd_status sectors_write_at(void* ctx, uint64_t offset, dd_view_u8 data)
{
	return dos_test_sectors_write((dos_test_sectors*)ctx, offset, data);
}

static dd_status sectors_resize(void* ctx, uint64_t size)
{
	dos_test_sectors* s = (dos_test_sectors*)ctx;
	reset(s);
	s->length = size;
	return DD_OK;
}

dd_file_reader dos_test_sectors_reader(dos_test_sectors* s)
{
	dd_file_reader r;
	r.size = sectors_size;
	r.read_at = sectors_read_at;
	r.ctx = s;
	return r;
}

dd_file_writer dos_test_sectors_writer(dos_test_sectors* s)
{
	dd_file_writer w;
	w.write_at = sectors_write_at;
	w.resize = sectors_resize;
	w.flush = NULL;
	w.ctx = s;
	return w;
}
