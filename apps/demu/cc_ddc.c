/* libdos by Zac Walker
 *
 * demu's call into ddc, which it links as a library: the options, the files ddc asks for, read from the host's disk,
 * and what ddc gives back - its diagnostics, the functions it kept and the program. ddc opens no file itself: every
 * source, and every place an #include may be, is asked of the loader here, which finds a name written DOS's way, with
 * either slash and, where names have case, whatever the case of each. ddc speaks dd.h's types: the command line's
 * texts become dd_strings here, and the result is one block from the caller's allocator. */

#include "demu.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"

#include <ddc.h>

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* A name the system can hold fits in this. */
	NAME_MAX_BYTES = 1024
};

/* The files ddc asks for, read from the host's disk into one buffer that grows to the largest of them: ddc copies a
   file's bytes before it asks for the next. */
typedef struct disk_sources
{
	const dd_allocator* alloc;
	dd_slice_u8 buffer;
	char path[DEMU_PATH_MAX];  /* the name asked for, with '/' between its parts */
	char found[DEMU_PATH_MAX]; /* the file it reaches */
	uint8_t names[NAME_MAX_BYTES];
} disk_sources;

static disk_sources sources;

static bool exists(const char* path)
{
	sys_file_info info;
	return sys_path_info(dd_string_cstr(path), &info, NULL) == DD_OK;
}

/* Appends part to sources.found, after a '/' unless it is empty or the root. */
static bool append_part(size_t* length, dd_string part)
{
	const bool slash = *length != 0 && sources.found[*length - 1] != '/';
	const size_t need = *length + (slash ? 1 : 0) + part.len + 1;
	if (need > sizeof sources.found)
	{
		return false;
	}
	if (slash)
	{
		sources.found[(*length)++] = '/';
	}
	if (part.len != 0)
	{
		memcpy(sources.found + *length, part.p, part.len);
	}
	*length += part.len;
	sources.found[*length] = 0;
	return true;
}

/* The entry of the folder sources.found names - "." when it is empty - whose name is part's whatever its case, into
   name, NUL-terminated: false when there is none that fits. */
static bool matching_entry(dd_string part, dd_slice_u8 name)
{
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (sys_dir_open(dd_string_cstr(sources.found[0] != 0 ? sources.found : "."), &it, NULL) != DD_OK)
	{
		return false;
	}
	bool matched = false;
	while (!matched)
	{
		sys_dir_entry entry;
		memset(&entry, 0, sizeof entry);
		size_t count = 0;
		if (sys_dir_next(&it, (sys_dir_entries){&entry, 1}, dd_slice_u8_make(sources.names, sizeof sources.names),
		                 &count, NULL) != DD_OK ||
		    count == 0)
		{
			break;
		}
		if (entry.name.len != part.len || entry.name.len >= name.len)
		{
			continue;
		}
		matched = true;
		for (size_t i = 0; i < part.len && matched; ++i)
		{
			matched = demu_upper((char)entry.name.p[i]) == demu_upper((char)part.p[i]);
		}
		if (matched)
		{
			memcpy(name.p, entry.name.p, part.len);
			name.p[part.len] = 0;
		}
	}
	sys_dir_close(&it);
	return matched;
}

/* The file a name written DOS's way reaches: with either slash, and where names have case, whatever the case of each
   part. A name that reaches nothing is given back as it was asked for. */
static const char* find_file(const char* name)
{
	const int made = snprintf(sources.path, sizeof sources.path, "%s", name);
	if (made < 0 || (size_t)made >= sizeof sources.path)
	{
		return name;
	}
	for (char* p = sources.path; *p != 0; ++p)
	{
		*p = *p == '\\' ? '/' : *p;
	}
	if (exists(sources.path) || demu_windows_paths())
	{
		return sources.path;
	}
	/* Each part is found as it is spelt, or else by the first entry of its folder that differs from it only in case. */
	size_t length = 0;
	sources.found[0] = 0;
	const char* p = sources.path;
	if (*p == '/')
	{
		sources.found[length++] = '/';
		sources.found[length] = 0;
	}
	while (*p != 0)
	{
		while (*p == '/')
		{
			++p;
		}
		const char* start = p;
		while (*p != 0 && *p != '/')
		{
			++p;
		}
		const dd_string part = dd_string_make((const uint8_t*)start, (size_t)(p - start));
		if (part.len == 0)
		{
			break;
		}
		const size_t before = length;
		if (!append_part(&length, part))
		{
			return sources.path;
		}
		if (!exists(sources.found))
		{
			char match[NAME_MAX_BYTES];
			length = before;
			sources.found[length] = 0;
			const bool found = matching_entry(part, dd_slice_of(match, sizeof match));
			if (!append_part(&length, found ? dd_string_cstr(match) : part))
			{
				return sources.path;
			}
		}
	}
	return sources.found;
}

/* The loader ddc calls; path is followed by a zero byte. The bytes it hands over stay in sources.buffer until it is
   called again. A file that cannot be read is one ddc does not find, so that it looks on through its include
   directories. */
static dd_status load_from_disk(void* ctx, const dd_string* path, dd_view_u8* bytes, dd_error* error)
{
	(void)ctx; /* it is &sources */
	const dd_string file = dd_string_cstr(find_file((const char*)path->p));
	size_t need = 0;
	const dd_status measured = sys_file_read_all(file, dd_slice_u8_make(NULL, 0), &need, NULL);
	if (measured == DD_OK)
	{
		*bytes = dd_view_u8_make(NULL, 0);
		return DD_OK;
	}
	if (measured != DD_TOO_SMALL)
	{
		return DD_NOT_FOUND;
	}
	if (need > sources.buffer.len)
	{
		size_t grown = sources.buffer.len * 2;
		grown = grown > need ? grown : need;
		uint8_t* p = (uint8_t*)dd_alloc(sources.alloc, grown);
		if (p == NULL)
		{
			return dd_fail(error, DD_NO_MEMORY, dd_string_cstr("no memory for a source file"));
		}
		dd_free(sources.alloc, sources.buffer.p, sources.buffer.len);
		sources.buffer = dd_slice_u8_make(p, grown);
	}
	size_t got = 0;
	if (sys_file_read_all(file, sources.buffer, &got, NULL) != DD_OK)
	{
		return DD_NOT_FOUND;
	}
	*bytes = dd_view_u8_make(sources.buffer.p, got);
	return DD_OK;
}

/* The last part of a source's path: after its last '/', and on Windows its last '\' or a drive's ':' too. */
static const char* leaf_of(const char* path)
{
	const char* leaf = path;
	const bool windows = demu_windows_paths();
	for (const char* p = path; *p != 0; ++p)
	{
		if (*p == '/' || (windows && (*p == '\\' || *p == ':')))
		{
			leaf = p + 1;
		}
	}
	return leaf;
}

/* The functions ddc kept, as a list to sort. */
typedef struct function_list
{
	ddc_function* p;
	size_t len;
} function_list;

/* Largest first, those the same size in the order ddc gave them: an insertion sort, which keeps that order. */
static void sort_largest_first(function_list list)
{
	for (size_t i = 1; i < list.len; ++i)
	{
		const ddc_function moving = list.p[i];
		size_t at = i;
		while (at > 0 && list.p[at - 1].size < moving.size)
		{
			list.p[at] = list.p[at - 1];
			--at;
		}
		list.p[at] = moving;
	}
}

/* Each function kept, with its address and size, largest first. */
static void print_map(const ddc_dos_result* result, const dd_allocator* alloc)
{
	char line[512];
	const size_t count = result->functions.len;
	size_t bytes = 0;
	ddc_function* copy = NULL;
	if (count != 0 && dd_mul_size(count, sizeof(ddc_function), &bytes))
	{
		copy = (ddc_function*)dd_alloc(alloc, bytes);
	}
	if (count != 0 && copy == NULL)
	{
		demu_write(SYS_STREAM_ERR, dd_string_cstr("demu: no memory for the map\n"));
		return;
	}
	if (count != 0)
	{
		memcpy(copy, result->functions.p, bytes);
	}
	const function_list list = {copy, count};
	sort_largest_first(list);
	int64_t total = 0;
	for (size_t i = 0; i < list.len; ++i)
	{
		total += (int64_t)list.p[i].size;
	}
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "%zu functions, %" PRId64 " bytes of them\n", list.len, total));
	for (size_t i = 0; i < list.len; ++i)
	{
		const int32_t size = (int32_t)list.p[i].size;
		const uint32_t address = list.p[i].address;
		const char* name = list.p[i].name.p != NULL ? (const char*)list.p[i].name.p : "";
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "  %6" PRId32 "  %04" PRIX32 "h  %s\n", size, address, name));
	}
	dd_free(alloc, copy, bytes);
}

/* The command line's texts as dd_strings, into out from at. */
static dd_view_string as_strings(demu_texts texts, dd_string* out, size_t* at)
{
	if (texts.len == 0)
	{
		return dd_view_string_make(NULL, 0);
	}
	const size_t first = *at;
	for (size_t i = 0; i < texts.len; ++i)
	{
		out[(*at)++] = dd_string_cstr(texts.p[i]);
	}
	return dd_view_string_make(out + first, texts.len);
}

bool demu_cc_compile(const demu_cc_request* request, const dd_allocator* alloc, dd_slice_u8* image)
{
	char line[DEMU_PATH_MAX + 128];
	if (request->sources.len == 0)
	{
		demu_write(SYS_STREAM_ERR, dd_string_cstr("demu: no C source to compile\n"));
		return false;
	}
	size_t text_count = 0;
	size_t text_bytes = 0;
	if (!dd_add_size(request->sources.len, request->includes.len, &text_count) ||
	    !dd_add_size(text_count, request->defines.len, &text_count) ||
	    !dd_mul_size(text_count, sizeof(dd_string), &text_bytes))
	{
		demu_write(SYS_STREAM_ERR, dd_string_cstr("demu: no memory for the command line\n"));
		return false;
	}
	dd_string* texts = dd_alloc(alloc, text_bytes);
	if (texts == NULL)
	{
		demu_write(SYS_STREAM_ERR, dd_string_cstr("demu: no memory for the command line\n"));
		return false;
	}
	size_t at = 0;
	const dd_view_string units = as_strings(request->sources, texts, &at);
	ddc_dos_options options;
	ddc_dos_options_init(&options);
	options.include_dirs = as_strings(request->includes, texts, &at);
	options.defines = as_strings(request->defines, texts, &at);
	switch (request->cpu)
	{
	case DEMU_CC_8086: options.cpu = DDC_CPU_8086; break;
	case DEMU_CC_386: options.cpu = DDC_CPU_386; break;
	}
	switch (request->format)
	{
	case DEMU_CC_COM: options.format = DDC_DOS_COM; break;
	case DEMU_CC_EXE: options.format = DDC_DOS_EXE; break;
	}
	options.optimisation = request->optimisation;
	if (request->stack > 0)
	{
		options.stack_size = (uint32_t)request->stack;
	}

	const ddc_sources loader = {load_from_disk, &sources};
	sources.alloc = alloc;
	sources.buffer = dd_slice_u8_make(NULL, 0);
	ddc_dos_result* result = NULL;
	dd_error error;
	memset(&error, 0, sizeof error);
	const dd_status status = ddc_dos_compile(&units, &loader, &options, alloc, &result, &error);
	bool ok = status == DD_OK && result != NULL;
	dd_free(alloc, sources.buffer.p, sources.buffer.len);
	sources.buffer = dd_slice_u8_make(NULL, 0);

	if (result != NULL && result->diagnostics.len != 0)
	{
		demu_write(SYS_STREAM_ERR, result->diagnostics);
	}
	if (status != DD_OK && status != DD_MALFORMED)
	{
		/* What the diagnostics cannot say: no memory, a source missing, or what the loader stopped for. */
		const dd_string words = error.text[0] != 0 ? dd_string_cstr(error.text) : dd_status_name(status);
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "demu: ddc: %.*s\n", (int)words.len, (const char*)words.p));
	}
	if (ok && request->map)
	{
		print_map(result, alloc);
	}
	if (ok)
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line,
		                    "%s: %zu bytes (%" PRId32 " code, %" PRId32 " data), %" PRId32 " zeroed above\n",
		                    leaf_of(request->sources.p[0]), result->image.len, (int32_t)result->code_size,
		                    (int32_t)result->data_size, (int32_t)result->bss_size));
		uint8_t* copy = result->image.len != 0 ? (uint8_t*)dd_alloc(alloc, result->image.len) : NULL;
		if (copy == NULL)
		{
			demu_write(SYS_STREAM_ERR, dd_string_cstr("demu: no memory for the program\n"));
			ok = false;
		}
		else
		{
			memcpy(copy, result->image.p, result->image.len);
			*image = dd_slice_u8_make(copy, result->image.len);
		}
	}
	ddc_dos_result_free(result, alloc);
	dd_free(alloc, texts, text_bytes);
	return ok;
}
