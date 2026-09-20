/* libdos by Zac Walker
 *
 * See lib-omf.h. A run reads the library it updates and the objects it is given whole, into an arena, then writes the
 * new library in two pieces: the header page and the modules, each starting on a page of its own, closed by the end
 * record; then MS LIB's dictionary, blocks of 37 buckets, each public name placed by LIB's hash and probing. Names
 * are found as LIB finds them, through the caller's map, and what goes wrong is said on stderr and makes the exit
 * code 1. */

#include "lib-omf.h"

#include "demu.h"

#include "libdesktop/base/check.h"
#include "libdesktop/sys/file.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* The OMF records LIB reads and writes. */
	OMF_THEADR = 0x80,
	OMF_MODEND = 0x8a,
	OMF_PUBDEF = 0x90,
	OMF_PUBDEF32 = 0x91,
	LIB_HEADER = 0xf0,
	LIB_END = 0xf1,
	/* MS LIB's page, and its dictionary's blocks and buckets. */
	LIB_PAGE_SIZE = 512,
	DICT_BLOCK_SIZE = 512,
	DICT_BUCKETS = 37,
	/* The tables a run holds. */
	LIB_MAX_MODULES = 256,
	LIB_MAX_SYMBOLS = 4096,
	/* The dictionary is tried this many times, larger each time, before LIB gives up. */
	DICT_ATTEMPTS = 5,
	/* A response file is read a line at a time, as C's fgets read it: up to this many bytes, less one. */
	LINE_ROOM = 1024
};

/* A public symbol: its name in its module's bytes, cut at a NUL as LIB's C strings were, and the page its module
   starts at. */
typedef struct lib_symbol
{
	dd_string name;
	uint32_t page;
} lib_symbol;

/* A module: its records, the name LIB was given or the library's THEADR names, and its page in the new library. */
typedef struct lib_module
{
	dd_view_u8 data;
	dd_string name;
	uint32_t page;
} lib_module;

/* A run's state: where it finds files, its memory, its tables and the names it builds, too large for a frame. */
typedef struct lib_state
{
	const demu_lib_files* files;
	dd_arena arena;
	bool verbose;
	uint32_t failures; /* a file not read or written, or more than the tables hold: the exit code is 1 */
	lib_module modules[LIB_MAX_MODULES];
	size_t module_count;
	lib_symbol symbols[LIB_MAX_SYMBOLS];
	size_t symbol_count;
	size_t symbols_dropped; /* public symbols past LIB_MAX_SYMBOLS */
	char host[DEMU_PATH_MAX];
	char name[DEMU_PATH_MAX];
	char library[DEMU_PATH_MAX];
	char response[DEMU_PATH_MAX];
	char line[LINE_ROOM];
} lib_state;

static lib_state lib;

/* ---- Text --------------------------------------------------------------------------------------------------- */

/* Says what went wrong on stderr: made is what snprintf answered, making it in lib.line. */
static void say(int made)
{
	demu_print(SYS_STREAM_ERR, dd_view_of(lib.line, sizeof lib.line), made);
}

/* text up to its first NUL, as C's strings stop there. */
static dd_string up_to_nul(dd_string text)
{
	const uint8_t* nul = text.len != 0 ? (const uint8_t*)memchr(text.p, 0, text.len) : NULL;
	return nul != NULL ? dd_string_make(text.p, (size_t)(nul - text.p)) : text;
}

static bool has_byte(dd_string text, uint8_t byte)
{
	return text.len != 0 && memchr(text.p, byte, text.len) != NULL;
}

/* Whether two module names are the same, ignoring case as LIB does. */
static bool same_name(dd_string a, dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (demu_upper((char)a.p[i]) != demu_upper((char)b.p[i]))
		{
			return false;
		}
	}
	return true;
}

/* text without what follows its last dot, the dot included. */
static dd_string without_extension(dd_string text)
{
	for (size_t i = text.len; i > 0; --i)
	{
		if (text.p[i - 1] == '.')
		{
			return dd_string_make(text.p, i - 1);
		}
	}
	return text;
}

/* ---- Files -------------------------------------------------------------------------------------------------- */

/* Opens a file by the name LIB was given, through the caller's map when there is one: a name it refuses is not
   opened. */
static bool lib_open(dd_string name, bool create, sys_file* file)
{
	dd_string path = name;
	if (lib.files != NULL && lib.files->map != NULL)
	{
		size_t length = 0;
		if (!lib.files->map(lib.files->ctx, name, dd_slice_u8_make((uint8_t*)lib.host, sizeof lib.host), &length))
		{
			return false;
		}
		path = dd_string_make((const uint8_t*)lib.host, length);
	}
	sys_open_mode mode;
	memset(&mode, 0, sizeof mode);
	mode.access = (uint32_t)(create ? SYS_ACCESS_WRITE : SYS_ACCESS_READ);
	mode.disposition = create ? SYS_CREATE_ALWAYS : SYS_OPEN_EXISTING;
	mode.share = SYS_SHARE_ALL;
	memset(file, 0, sizeof *file);
	return sys_file_open(path, mode, file, NULL) == DD_OK;
}

/* An open file, read into the run's arena and closed: false for an empty file or one there is no memory for. *data
   holds what could be read, as C's fread counted it, and *whole says it was all of it. */
static bool read_open_file(sys_file* file, dd_view_u8* data, bool* whole)
{
	uint64_t size = 0;
	const bool sized = sys_file_size(file, &size, NULL) == DD_OK && size != 0 && (uint64_t)(size_t)size == size;
	uint8_t* bytes = sized ? (uint8_t*)dd_arena_alloc_uninit(&lib.arena, (size_t)size, 1) : NULL;
	size_t got = 0;
	const bool read = bytes != NULL &&
	                  sys_file_read_at(file, 0, dd_slice_u8_make(bytes, (size_t)size), &got, NULL) == DD_OK;
	sys_file_close(file);
	got = got <= size ? got : 0;
	*data = dd_view_u8_make(bytes, bytes != NULL ? got : 0);
	*whole = read && got == size;
	return bytes != NULL;
}

/* The NUL-terminated text of a name with suffix after it, in lib.name. */
static dd_string named(dd_string name, const char* suffix)
{
	const int made = snprintf(lib.name, sizeof lib.name, "%.*s%s", demu_width(name.len), demu_chars(name), suffix);
	const size_t length = made < 0 ? 0 : ((size_t)made < sizeof lib.name ? (size_t)made : sizeof lib.name - 1);
	return dd_string_make((const uint8_t*)lib.name, length);
}

/* An object file's bytes: the name as it is when it has an extension, else with .OBJ; then with .obj after it, then the
   name exactly. */
static bool read_object(dd_string path, dd_view_u8* data)
{
	sys_file file;
	bool opened = lib_open(has_byte(path, '.') ? path : named(path, ".OBJ"), false, &file);
	if (!opened)
	{
		opened = lib_open(named(path, ".obj"), false, &file);
	}
	if (!opened)
	{
		opened = lib_open(path, false, &file);
	}
	if (!opened)
	{
		say(snprintf(lib.line, sizeof lib.line, "lib: cannot open '%.*s'\n", demu_width(path.len), demu_chars(path)));
		return false;
	}
	bool whole = false;
	return read_open_file(&file, data, &whole);
}

/* ---- OMF ---------------------------------------------------------------------------------------------------- */

/* An OMF record as it is read: its type, and its contents without the checksum that ends them. */
typedef struct omf_record
{
	uint8_t type;
	dd_view_u8 body;
} omf_record;

/* The record at the reader, which moves past it: false, with the reader failed, for one that runs past the end. Its
   length counts its contents and the checksum, which LIB does not check; a length of 0 leaves room for neither. */
static bool read_record(dd_reader* r, omf_record* record)
{
	record->type = dd_read_u8(r);
	const uint16_t length = dd_read_u16le(r);
	record->body = dd_read_bytes(r, length != 0 ? (size_t)length - 1 : 0);
	dd_read_skip(r, length != 0 ? 1 : 0);
	return !r->failed;
}

/* An index field: one byte below 80h, else two, the first's low seven bits the high byte. */
static uint32_t read_index(dd_reader* r)
{
	const uint32_t first = dd_read_u8(r);
	return first < 0x80 ? first : (first & 0x7f) << 8 | dd_read_u8(r);
}

/* The public names of a PUBDEF record, whose module starts on page: the group index and the segment index, a frame
   when the segment is 0, then each name with its offset - two bytes, or four in a PUBDEF32 - and its type index. A
   name that runs past the record is not taken, and ends the record. */
static void add_publics(const omf_record* record, uint32_t page)
{
	dd_reader body = dd_reader_make(record->body);
	(void)read_index(&body); /* the group */
	if (read_index(&body) == 0)
	{
		dd_read_skip(&body, 2); /* the frame of a segment that has no index */
	}
	while (!body.failed && dd_reader_left(&body) != 0)
	{
		const uint8_t name_length = dd_read_u8(&body);
		const dd_view_u8 name = dd_read_bytes(&body, name_length);
		dd_read_skip(&body, record->type == OMF_PUBDEF32 ? 4 : 2);
		(void)read_index(&body); /* the type */
		if (body.failed || name_length == 0)
		{
			break;
		}
		if (lib.symbol_count < LIB_MAX_SYMBOLS)
		{
			lib_symbol* symbol = &lib.symbols[lib.symbol_count++];
			symbol->name = up_to_nul(dd_string_of_bytes(name));
			symbol->page = page;
		}
		else
		{
			++lib.symbols_dropped;
		}
	}
}

/* The public symbols of a module's PUBDEF records, which start on page. A record that runs past the module ends the
   reading. */
static void extract_publics(dd_view_u8 data, uint32_t page)
{
	dd_reader records = dd_reader_make(data);
	omf_record record;
	while (dd_reader_left(&records) >= 3 && read_record(&records, &record))
	{
		if ((record.type == OMF_PUBDEF || record.type == OMF_PUBDEF32) && record.body.len >= 2)
		{
			add_publics(&record, page);
		}
		if (record.type == OMF_MODEND || record.type == OMF_MODEND + 1)
		{
			break;
		}
	}
}

/* A library that is not there yet is not an error: LIB creates it. One that is has its modules read, each from its
   THEADR to its MODEND, a page or more apiece. */
static void read_library(dd_string path)
{
	sys_file file;
	dd_view_u8 data;
	bool whole = false;
	if (!lib_open(path, false, &file) || !read_open_file(&file, &data, &whole) || !whole)
	{
		return;
	}
	/* The header record fills the first page, which gives the page size. */
	dd_reader r = dd_reader_make(data);
	omf_record header;
	if (!read_record(&r, &header) || header.type != LIB_HEADER || r.pos < 4)
	{
		return;
	}
	const size_t page_size = r.pos;
	size_t offset = page_size;
	for (;;)
	{
		/* A module is its THEADR and the records after it, to its MODEND or to a record that runs past the end. */
		dd_reader records = dd_reader_make(data);
		dd_read_seek(&records, offset);
		omf_record theadr;
		if (dd_reader_left(&records) < 3 || !read_record(&records, &theadr) || theadr.type != OMF_THEADR)
		{
			break;
		}
		const size_t start = offset;
		size_t end = records.pos;
		omf_record record = theadr;
		while (record.type != OMF_MODEND && record.type != OMF_MODEND + 1 && dd_reader_left(&records) >= 3 &&
		       read_record(&records, &record))
		{
			end = records.pos;
		}
		const size_t size = end - start;
		if (size < 4)
		{
			break;
		}
		if (lib.module_count >= LIB_MAX_MODULES)
		{
			say(snprintf(lib.line, sizeof lib.line, "lib: '%.*s' has more than %d modules\n", demu_width(path.len),
			             demu_chars(path), (int)LIB_MAX_MODULES));
			++lib.failures;
			break;
		}
		lib_module* module = &lib.modules[lib.module_count++];
		dd_reader bytes = dd_reader_make(data);
		dd_read_seek(&bytes, start);
		module->data = dd_read_bytes(&bytes, size);
		/* THEADR names the module: a length, then the name. */
		dd_reader title = dd_reader_make(theadr.body);
		const uint8_t name_length = dd_read_u8(&title);
		const dd_view_u8 name = dd_read_bytes(&title, name_length);
		module->name = !title.failed && name_length != 0 ? up_to_nul(dd_string_of_bytes(name))
		                                                 : dd_string_make(NULL, 0);
		module->page = 0;
		offset = (end + page_size - 1) / page_size * page_size;
	}
}

/* ---- The dictionary ----------------------------------------------------------------------------------------- */

static uint16_t rotate_left_2(uint16_t a)
{
	return (uint16_t)((uint32_t)a << 2 | (uint32_t)a >> 14);
}

static uint16_t rotate_right_2(uint16_t a)
{
	return (uint16_t)((uint32_t)a << 14 | (uint32_t)a >> 2);
}

/* Where MS LIB's hash puts a name: its first block and bucket, and the steps it probes on by. */
typedef struct lib_hash
{
	uint32_t block;
	uint32_t block_step;
	uint32_t bucket;
	uint32_t bucket_step;
} lib_hash;

static lib_hash hash_of(dd_string name, uint32_t blocks)
{
	size_t left = 0;
	size_t right = name.len;
	uint16_t count = (uint16_t)name.len;
	uint16_t block = (uint16_t)(count | 0x20);
	uint16_t block_step = 0;
	uint16_t bucket = 0;
	uint16_t bucket_step = (uint16_t)(count | 0x20);
	for (;;)
	{
		--right;
		uint16_t c = (uint16_t)(name.p[right] | 0x20);
		block_step = (uint16_t)(c ^ rotate_left_2(block_step));
		bucket = (uint16_t)(c ^ rotate_right_2(bucket));
		if (--count == 0)
		{
			break;
		}
		c = (uint16_t)(name.p[left++] | 0x20);
		block = (uint16_t)(c ^ rotate_left_2(block));
		bucket_step = (uint16_t)(c ^ rotate_right_2(bucket_step));
	}
	lib_hash h;
	h.bucket = bucket % DICT_BUCKETS;
	h.bucket_step = bucket_step % DICT_BUCKETS;
	h.bucket_step = h.bucket_step != 0 ? h.bucket_step : 1;
	h.block = block % blocks;
	h.block_step = block_step % blocks;
	h.block_step = h.block_step != 0 ? h.block_step : 1;
	return h;
}

/* Places a symbol in the dictionary, which has blocks blocks, each with its fill point - the next even byte free, from
   38, past the buckets - in fill: false when no block it probes has room. */
static bool place_symbol(dd_slice_u8 dictionary, dd_slice_u32 fill, const lib_symbol* symbol)
{
	/* A name with nothing in it has no hash, and is left out. */
	if (symbol->name.len == 0)
	{
		return true;
	}
	const uint32_t blocks = (uint32_t)fill.len;
	const lib_hash h = hash_of(symbol->name, blocks);
	const size_t entry_size = 1 + symbol->name.len + 2;
	uint32_t block_index = h.block;
	uint32_t bucket = h.bucket;
	for (uint32_t probe = 0; probe < blocks; ++probe)
	{
		uint8_t* block = dictionary.p + (size_t)block_index * DICT_BLOCK_SIZE;
		for (uint32_t step = 0; step < DICT_BUCKETS; ++step)
		{
			if (block[bucket] == 0)
			{
				/* An empty bucket: the name goes here, or this block has no room for it. */
				const uint32_t at = fill.p[block_index];
				if (at + entry_size > DICT_BLOCK_SIZE)
				{
					break;
				}
				block[bucket] = (uint8_t)(at / 2);
				block[at] = (uint8_t)symbol->name.len;
				memcpy(block + at + 1, symbol->name.p, symbol->name.len);
				block[at + 1 + symbol->name.len] = (uint8_t)symbol->page;
				block[at + 2 + symbol->name.len] = (uint8_t)(symbol->page >> 8);
				fill.p[block_index] = (uint32_t)(at + entry_size + 1) & ~(uint32_t)1;
				return true;
			}
			bucket += h.bucket_step;
			bucket = bucket >= DICT_BUCKETS ? bucket - DICT_BUCKETS : bucket;
		}
		block_index += h.block_step;
		block_index = block_index >= blocks ? block_index - blocks : block_index;
		bucket = h.bucket;
	}
	return false;
}

/* The dictionary of blocks blocks, in the arena: empty when a symbol finds no room, and more blocks are needed. */
static dd_slice_u8 build_dictionary(uint32_t blocks)
{
	const size_t size = (size_t)blocks * DICT_BLOCK_SIZE;
	uint8_t* bytes = (uint8_t*)dd_arena_alloc(&lib.arena, size, 8);
	uint32_t* fill = (uint32_t*)dd_arena_array(&lib.arena, blocks, sizeof(uint32_t), _Alignof(uint32_t));
	if (bytes == NULL || fill == NULL)
	{
		return dd_slice_u8_make(NULL, 0);
	}
	const dd_slice_u32 fills = {fill, blocks};
	for (size_t i = 0; i < fills.len; ++i)
	{
		fills.p[i] = (DICT_BUCKETS + 1) & ~1;
	}
	const dd_slice_u8 dictionary = dd_slice_u8_make(bytes, size);
	for (size_t s = 0; s < lib.symbol_count; ++s)
	{
		if (!place_symbol(dictionary, fills, &lib.symbols[s]))
		{
			return dd_slice_u8_make(NULL, 0);
		}
	}
	return dictionary;
}

/* ---- Writing ------------------------------------------------------------------------------------------------ */

/* Little-endian fields at a place in what is written: the low byte of value, then the next. */
static void put_u8(dd_slice_u8 bytes, size_t at, uint32_t value)
{
	LD_CHECK(bytes.p != NULL && at < bytes.len);
	bytes.p[at] = (uint8_t)value;
}

static void put_u16(dd_slice_u8 bytes, size_t at, uint32_t value)
{
	put_u8(bytes, at, value);
	put_u8(bytes, at + 1, value >> 8);
}

static void put_u32(dd_slice_u8 bytes, size_t at, uint32_t value)
{
	put_u16(bytes, at, value);
	put_u16(bytes, at + 2, value >> 16);
}

/* The blocks the dictionary starts with: one for every eight symbols and one more, rounded up to a prime where the
   table has one. */
static uint32_t first_blocks(void)
{
	static const uint32_t primes[] = {1,  2,  3,  5,  7,  11, 13, 17, 19, 23, 29, 31, 37,
	                                  41, 43, 47, 53, 59, 61, 67, 71, 73, 79, 83, 89, 97};
	if (lib.symbol_count == 0)
	{
		return 1;
	}
	const uint32_t blocks = (uint32_t)(lib.symbol_count / 8 + 1);
	for (size_t i = 0; i < sizeof primes / sizeof primes[0]; ++i)
	{
		if (primes[i] >= blocks)
		{
			return primes[i];
		}
	}
	return blocks;
}

/* Writes the library: its pages assigned and its symbols gathered, the header, the modules a page apiece or more, the
   end record that pads to where the dictionary starts, and the dictionary, made larger until every symbol has room. */
static void write_library(dd_string path)
{
	sys_file file;
	if (!lib_open(path, true, &file))
	{
		say(snprintf(lib.line, sizeof lib.line, "lib: cannot create '%.*s'\n", demu_width(path.len), demu_chars(path)));
		++lib.failures;
		return;
	}
	uint32_t page = 1; /* page 0 is the header */
	lib.symbol_count = 0;
	lib.symbols_dropped = 0;
	for (size_t m = 0; m < lib.module_count; ++m)
	{
		lib.modules[m].page = page;
		extract_publics(lib.modules[m].data, page);
		page += (uint32_t)((lib.modules[m].data.len + LIB_PAGE_SIZE - 1) / LIB_PAGE_SIZE);
	}
	if (lib.symbols_dropped != 0)
	{
		say(snprintf(lib.line, sizeof lib.line, "lib: more than %d public symbols\n", (int)LIB_MAX_SYMBOLS));
		++lib.failures;
	}
	uint32_t blocks = first_blocks();

	/* The modules end where the last one does; the end record fills the gap from there to the next page, so the
	   dictionary starts on one - or just past it, when the gap is too small for the record. */
	const size_t pages_end = (size_t)page * LIB_PAGE_SIZE;
	size_t modules_end = LIB_PAGE_SIZE;
	for (size_t m = 0; m < lib.module_count; ++m)
	{
		modules_end = (size_t)lib.modules[m].page * LIB_PAGE_SIZE + lib.modules[m].data.len;
	}
	const size_t padding = pages_end >= modules_end + 3 ? pages_end - modules_end - 3 : 0;
	const size_t dictionary_at = modules_end + 3 + padding;
	const dd_slice_u8 prefix = dd_slice_u8_make((uint8_t*)dd_arena_alloc(&lib.arena, dictionary_at, 8), dictionary_at);
	bool written = prefix.p != NULL;
	if (written)
	{
		put_u8(prefix, 0, LIB_HEADER);
		put_u16(prefix, 1, LIB_PAGE_SIZE - 3);
		put_u32(prefix, 3, (uint32_t)dictionary_at);
		put_u16(prefix, 7, blocks);
		put_u8(prefix, 9, 0); /* case-sensitive */
		for (size_t m = 0; m < lib.module_count; ++m)
		{
			const lib_module* module = &lib.modules[m];
			const size_t at = (size_t)module->page * LIB_PAGE_SIZE;
			LD_CHECK(at <= prefix.len && module->data.len <= prefix.len - at);
			if (module->data.len != 0)
			{
				memcpy(prefix.p + at, module->data.p, module->data.len);
			}
		}
		put_u8(prefix, modules_end, LIB_END);
		put_u16(prefix, modules_end + 1, (uint32_t)padding);
	}
	dd_slice_u8 dictionary = dd_slice_u8_make(NULL, 0);
	for (uint32_t attempt = 0; written && attempt < DICT_ATTEMPTS && dictionary.len == 0; ++attempt)
	{
		const dd_arena_mark mark = dd_arena_save(&lib.arena);
		dictionary = build_dictionary(blocks);
		if (dictionary.len == 0)
		{
			dd_arena_restore(&lib.arena, mark);
			blocks = blocks * 2 + 1;
			put_u16(prefix, 7, blocks);
		}
	}
	if (written)
	{
		size_t done = 0;
		written = sys_file_write_at(&file, 0, dd_slice_u8_view(prefix), &done, NULL) == DD_OK && done == dictionary_at;
	}
	if (written && dictionary.len != 0)
	{
		size_t done = 0;
		written = sys_file_write_at(&file, dictionary_at, dd_slice_u8_view(dictionary), &done, NULL) == DD_OK &&
		          done == dictionary.len;
	}
	sys_file_close(&file);
	if (!written || dictionary.len == 0)
	{
		say(snprintf(lib.line, sizeof lib.line, "lib: could not write '%.*s'\n", demu_width(path.len),
		             demu_chars(path)));
		++lib.failures;
		return;
	}
	if (lib.verbose)
	{
		say(snprintf(lib.line, sizeof lib.line, "  lib: wrote '%.*s' (%zu modules, %zu symbols)\n",
		             demu_width(path.len), demu_chars(path), lib.module_count, lib.symbol_count));
	}
}

/* ---- The commands ------------------------------------------------------------------------------------------- */

/* The module whose name - its last part, without its extension - is name's, without its extension, whatever the case:
   its index, or the count of modules when there is none. */
static size_t find_module(dd_string name)
{
	const dd_string search = without_extension(name);
	for (size_t i = 0; i < lib.module_count; ++i)
	{
		dd_string base = lib.modules[i].name;
		for (size_t j = base.len; j > 0; --j)
		{
			if (base.p[j - 1] == '\\' || base.p[j - 1] == '/')
			{
				base = dd_string_make(base.p + j, base.len - j);
				break;
			}
		}
		if (same_name(without_extension(base), search))
		{
			return i;
		}
	}
	return lib.module_count;
}

static void remove_module(size_t index)
{
	if (index >= lib.module_count)
	{
		return;
	}
	/* Its bytes stay in the arena until the run ends. */
	for (size_t i = index; i + 1 < lib.module_count; ++i)
	{
		lib.modules[i] = lib.modules[i + 1];
	}
	--lib.module_count;
}

static void add_module(dd_string name)
{
	if (lib.module_count >= LIB_MAX_MODULES)
	{
		say(snprintf(lib.line, sizeof lib.line, "lib: more than %d modules\n", (int)LIB_MAX_MODULES));
		++lib.failures;
		return;
	}
	dd_view_u8 data;
	if (!read_object(name, &data))
	{
		++lib.failures;
		return;
	}
	lib_module* module = &lib.modules[lib.module_count++];
	module->data = data;
	module->name = name;
	module->page = 0;
}

/* The text from at to the end of text. */
static dd_string rest_of(dd_string text, size_t at)
{
	return at < text.len ? dd_string_make(text.p + at, text.len - at) : dd_string_make(NULL, 0);
}

static size_t skip_blanks(dd_string text, size_t at)
{
	while (at < text.len && (text.p[at] == ' ' || text.p[at] == '\t'))
	{
		++at;
	}
	return at;
}

/* A module's name from at: up to the next operator, blank or ';' - or ',' and '&' when they end one - without the
   control characters it ends in. *at moves past it. */
static dd_string module_token(dd_string text, size_t* at, bool stop_comma, bool stop_amp)
{
	const size_t start = *at;
	size_t end = start;
	while (end < text.len)
	{
		const uint8_t c = text.p[end];
		if (c == '+' || c == '-' || c == ' ' || c == '\t' || c == ';' || (stop_comma && c == ',') ||
		    (stop_amp && c == '&'))
		{
			break;
		}
		++end;
	}
	*at = end;
	size_t length = end - start;
	while (length > 0 && text.p[start + length - 1] <= ' ')
	{
		--length;
	}
	return dd_string_make(text.p + start, length);
}

/* Carries out "+A.OBJ -B -+C" up to a ';': adds, removes and replaces modules. On a command line a ',' ends the
   operations and starts the list file, which is passed over; in a response file a '&' ends a line's. */
static void apply_operations(dd_string text, bool stop_comma, bool stop_amp)
{
	size_t at = 0;
	while (at < text.len && text.p[at] != ';')
	{
		at = skip_blanks(text, at);
		if (at >= text.len || text.p[at] == ';')
		{
			break;
		}
		const uint8_t c = text.p[at];
		if (c == '+')
		{
			at = skip_blanks(text, at + 1);
			const dd_string name = module_token(text, &at, stop_comma, stop_amp);
			if (name.len > 0)
			{
				add_module(name);
			}
		}
		else if (c == '-')
		{
			at = skip_blanks(text, at + 1);
			const bool replace = at < text.len && text.p[at] == '+';
			if (replace)
			{
				at = skip_blanks(text, at + 1);
			}
			const dd_string name = module_token(text, &at, stop_comma, stop_amp);
			remove_module(find_module(name));
			if (replace)
			{
				add_module(name);
			}
		}
		else if (stop_comma && c == ',')
		{
			++at;
			while (at < text.len && text.p[at] != ';' && text.p[at] != ',')
			{
				++at;
			}
		}
		else
		{
			++at;
		}
	}
}

/* A library's name as the command gave it, with .lib after it when it has no extension, in lib.library. */
static dd_string library_name(dd_string name)
{
	const bool extension = has_byte(name, '.');
	const int made = snprintf(lib.library, sizeof lib.library, "%.*s%s", demu_width(name.len), demu_chars(name),
	                          extension ? "" : ".lib");
	const size_t length = made < 0 ? 0 : ((size_t)made < sizeof lib.library ? (size_t)made : sizeof lib.library - 1);
	return dd_string_make((const uint8_t*)lib.library, length);
}

/* The next line of a response file from *at, as C's fgets read one: up to LINE_ROOM - 1 bytes, or to the end of a
   line, its line feed included; empty at the end. */
static dd_string next_line(dd_string text, size_t* at)
{
	const size_t start = *at;
	size_t end = start;
	while (end < text.len && end - start < LINE_ROOM - 1)
	{
		if (text.p[end++] == '\n')
		{
			break;
		}
	}
	*at = end;
	return dd_string_make(text.p + start, end - start);
}

/* A response file: the library on its first line, a line passed over, then operations, a line's ending at '&' and
   everything at ';'. A new library is written from the modules listed, rather than the one there being updated. */
static void run_response_file(dd_string path)
{
	sys_file file;
	dd_view_u8 data;
	if (!lib_open(path, false, &file))
	{
		say(snprintf(lib.line, sizeof lib.line, "lib: cannot open response file '%.*s'\n", demu_width(path.len),
		             demu_chars(path)));
		++lib.failures;
		return;
	}
	bool whole = false;
	if (!read_open_file(&file, &data, &whole))
	{
		data = dd_view_u8_make(NULL, 0);
	}
	/* Read as text is read on DOS and Windows: a line ends in a line feed, a carriage return before it is dropped, and
	   Ctrl+Z ends the file. A carriage return is held until what follows it is known. */
	const size_t room = data.len != 0 ? data.len : 1;
	dd_writer text = dd_writer_make(dd_slice_u8_make((uint8_t*)dd_arena_alloc_uninit(&lib.arena, room, 1), room));
	dd_reader file_text = dd_reader_make(data);
	bool held = false;
	while (dd_reader_left(&file_text) != 0)
	{
		const uint8_t c = dd_read_u8(&file_text);
		if (c == 0x1a)
		{
			break;
		}
		if (held && c != '\n')
		{
			dd_write_u8(&text, '\r');
		}
		held = c == '\r';
		if (!held)
		{
			dd_write_u8(&text, c);
		}
	}
	if (held)
	{
		dd_write_u8(&text, '\r');
	}
	const dd_string contents = dd_string_of_bytes(dd_writer_written(&text));
	dd_string library = dd_string_make(NULL, 0);
	uint32_t number = 0;
	size_t at = 0;
	while (at < contents.len)
	{
		dd_string line = up_to_nul(next_line(contents, &at));
		while (line.len > 0 && line.p[line.len - 1] <= ' ')
		{
			--line.len;
		}
		++number;
		if (number == 1)
		{
			library = library_name(line);
			continue;
		}
		if (number == 2)
		{
			continue;
		}
		line = rest_of(line, skip_blanks(line, 0));
		const uint8_t* semicolon = line.len != 0 ? (const uint8_t*)memchr(line.p, ';', line.len) : NULL;
		if (semicolon != NULL)
		{
			line.len = (size_t)(semicolon - line.p);
		}
		if (line.len > 0 && line.p[line.len - 1] == '&')
		{
			--line.len;
		}
		apply_operations(line, false, true);
	}
	if (library.len != 0)
	{
		write_library(library);
	}
	else
	{
		say(snprintf(lib.line, sizeof lib.line, "lib: '%.*s' names no library\n", demu_width(path.len),
		             demu_chars(path)));
		++lib.failures;
	}
}

uint8_t demu_lib_run(dd_string args, const demu_lib_files* files, bool verbose, const dd_allocator* alloc)
{
	lib.files = files;
	lib.verbose = verbose;
	lib.failures = 0;
	lib.module_count = 0;
	lib.symbol_count = 0;
	lib.symbols_dropped = 0;
	dd_arena_init_growable(&lib.arena, alloc, 0);

	const dd_string tail = up_to_nul(args);
	size_t at = skip_blanks(tail, 0);
	if (at < tail.len && tail.p[at] == '@')
	{
		/* Its path, up to a blank or a ';', is kept: the names it lists are read into lib.name. */
		const size_t start = ++at;
		while (at < tail.len && tail.p[at] != ' ' && tail.p[at] != '\t' && tail.p[at] != ';')
		{
			++at;
		}
		const int made = snprintf(lib.response, sizeof lib.response, "%.*s", demu_width(at - start),
		                          (const char*)tail.p + start);
		const size_t length = made < 0 ? 0 : ((size_t)made < sizeof lib.response ? (size_t)made : 0);
		run_response_file(dd_string_make((const uint8_t*)lib.response, length));
	}
	else
	{
		/* lib library[+obj1+obj2...] [operations],listfile; */
		const size_t start = at;
		while (at < tail.len && tail.p[at] != ' ' && tail.p[at] != '\t' && tail.p[at] != ',' && tail.p[at] != ';' &&
		       tail.p[at] != '+' && tail.p[at] != '-')
		{
			++at;
		}
		const dd_string library = library_name(dd_string_make(tail.p + start, at - start));
		read_library(library);
		apply_operations(rest_of(tail, at), true, false);
		write_library(library);
	}
	dd_arena_free(&lib.arena);
	return lib.failures != 0 ? 1 : 0;
}
