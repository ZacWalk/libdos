/* libdos by Zac Walker
 *
 * See scratch.h. The host's separator is the one its temporary folder's path uses: '/' when the path starts with one,
 * else '\'. */

#include "scratch.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/sys/time.h"

#include <string.h>

enum
{
	/* The deepest folder removed below the scratch folder. */
	SCRATCH_DEPTH = 8,
	/* A name the system can hold fits in this. */
	SCRATCH_NAME_MAX = 1024,
	/* The random part of a scratch folder's name, in hex digits. */
	SCRATCH_RANDOM_DIGITS = 16,
	/* The abandoned folders a listing of the temporary folder collects before they are removed, and the listings one
	   making of a folder takes at the most: a later run removes any more. */
	SCRATCH_ABANDONED = 16,
	SCRATCH_ABANDONED_PASSES = 16
};

/* What a scratch folder's name starts with: then its random part. */
static const char scratch_prefix[] = "libdos-tests-";

/* A scratch folder last written this long ago is one a killed run left: a day, in sys's 100-nanosecond ticks. */
static const int64_t scratch_abandoned_ticks = INT64_C(24) * 60 * 60 * 10000000;

static bool is_separator(uint8_t c)
{
	return c == '/' || c == '\\';
}

/* base, then relative under it with the host's separator between its parts, NUL-terminated in storage; empty when it
   does not fit. */
static dd_string join(dd_string base, char separator, const char* relative, dd_slice_u8 storage)
{
	const size_t extra = strlen(relative);
	const size_t need = base.len + (extra != 0 ? extra + 1 : 0) + 1;
	if (storage.len < need || base.len == 0)
	{
		return dd_string_make(NULL, 0);
	}
	memmove(storage.p, base.p, base.len);
	size_t at = base.len;
	if (extra != 0)
	{
		storage.p[at++] = (uint8_t)separator;
		for (size_t i = 0; i < extra; ++i)
		{
			storage.p[at++] = (uint8_t)(relative[i] == '/' ? separator : relative[i]);
		}
	}
	storage.p[at] = 0;
	return dd_string_make(storage.p, at);
}

static dd_string root_of(const dos_scratch* s)
{
	return dd_string_make((const uint8_t*)s->root, s->len);
}

/* The path in the first len bytes of storage, then separator and name, NUL-terminated there; empty when it does not
   fit. */
static dd_string append(dd_slice_u8 storage, size_t len, char separator, dd_string name)
{
	if (len == 0 || len >= storage.len || name.len + 2 > storage.len - len)
	{
		return dd_string_make(NULL, 0);
	}
	storage.p[len] = (uint8_t)separator;
	memcpy(storage.p + len + 1, name.p, name.len);
	storage.p[len + 1 + name.len] = 0;
	return dd_string_make(storage.p, len + 1 + name.len);
}

/* Removes what is in the folder whose path is the first len bytes of storage, then the folder: an entry at a time, each
   listing closed before its entry goes, read-only cleared first so that Windows lets it go. Each entry's path is made
   after the folder's in storage, which the whole walk shares. */
static void remove_tree(dd_slice_u8 storage, size_t len, char separator, uint32_t depth)
{
	const dd_string path = dd_string_make(storage.p, len);
	for (;;)
	{
		sys_dir_iter it;
		memset(&it, 0, sizeof it);
		if (sys_dir_open(path, &it, NULL) != DD_OK)
		{
			break;
		}
		uint8_t names[SCRATCH_NAME_MAX];
		sys_dir_entry entry;
		memset(&entry, 0, sizeof entry);
		sys_dir_entries entries = {&entry, 1};
		size_t found = 0;
		const dd_status listed = sys_dir_next(&it, entries, dd_slice_u8_make(names, sizeof names), &found, NULL);
		sys_dir_close(&it); /* the entry's name is in names, which outlasts the listing */
		if (listed != DD_OK || found == 0 || entry.name.len == 0)
		{
			break;
		}
		const dd_string child = append(storage, len, separator, entry.name);
		if (child.len == 0)
		{
			break;
		}
		(void)sys_path_set_attributes(child, 0, NULL); /* a file system with no attributes has nothing to clear */
		if (entry.info.kind == SYS_KIND_DIRECTORY && depth < SCRATCH_DEPTH)
		{
			remove_tree(storage, child.len, separator, depth + 1);
		}
		else if (sys_path_delete(child, NULL) != DD_OK)
		{
			break;
		}
		sys_file_info info;
		if (sys_path_info(child, &info, NULL) == DD_OK)
		{
			break; /* it would not go: stop rather than meet it again */
		}
	}
	(void)sys_path_set_attributes(path, 0, NULL);
	(void)sys_dir_remove(path, NULL); /* what would not go is left for the system's own cleaning */
}

/* Whether name is a scratch folder's: the prefix, then the random part in lower-case hex. Nothing else in the temporary
   folder is one, however its name begins. */
static bool is_scratch_name(dd_string name)
{
	const size_t lead = sizeof scratch_prefix - 1;
	if (name.len != lead + SCRATCH_RANDOM_DIGITS || memcmp(name.p, scratch_prefix, lead) != 0)
	{
		return false;
	}
	for (size_t i = lead; i < name.len; ++i)
	{
		const uint8_t c = name.p[i];
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
		{
			return false;
		}
	}
	return true;
}

/* Removes the scratch folders in temp that were last written a day ago or more: those of runs that were killed before
   they could remove their own, which no run still going owns. Each listing collects a few, which are removed once it is
   closed, until one finds none. */
static void remove_abandoned(dd_string temp, char separator)
{
	const int64_t now = sys_utc_now();
	for (uint32_t pass = 0; pass < SCRATCH_ABANDONED_PASSES; ++pass)
	{
		char found[SCRATCH_ABANDONED][sizeof scratch_prefix + SCRATCH_RANDOM_DIGITS];
		size_t count = 0;
		sys_dir_iter it;
		memset(&it, 0, sizeof it);
		if (sys_dir_open(temp, &it, NULL) != DD_OK)
		{
			return;
		}
		while (count < SCRATCH_ABANDONED)
		{
			uint8_t names[SCRATCH_NAME_MAX];
			sys_dir_entry entry;
			memset(&entry, 0, sizeof entry);
			sys_dir_entries entries = {&entry, 1};
			size_t listed = 0;
			if (sys_dir_next(&it, entries, dd_slice_u8_make(names, sizeof names), &listed, NULL) != DD_OK ||
			    listed == 0)
			{
				break;
			}
			if (entry.info.kind == SYS_KIND_DIRECTORY && is_scratch_name(entry.name) &&
			    entry.info.modified != SYS_TIME_UNSET && now - entry.info.modified >= scratch_abandoned_ticks)
			{
				memcpy(found[count], entry.name.p, entry.name.len);
				found[count][entry.name.len] = '\0';
				++count;
			}
		}
		sys_dir_close(&it);
		for (size_t i = 0; i < count; ++i)
		{
			uint8_t storage[DOS_SCRATCH_PATH_MAX];
			const dd_slice_u8 room = dd_slice_u8_make(storage, sizeof storage);
			const dd_string path = join(temp, separator, found[i], room);
			if (path.len != 0)
			{
				remove_tree(room, path.len, separator, 0);
			}
		}
		if (count < SCRATCH_ABANDONED)
		{
			return;
		}
	}
}

bool dos_scratch_make(dd_test* t, dos_scratch* s)
{
	memset(s, 0, sizeof *s);
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	dd_string temp = dd_string_make(NULL, 0);
	if (!DD_EXPECT_OK(t, sys_folder_path(SYS_FOLDER_TEMP, dd_slice_u8_make(storage, sizeof storage), &temp, NULL)) ||
	    !DD_EXPECT(t, temp.len != 0))
	{
		return false;
	}
	s->separator = temp.p[0] == '/' ? '/' : '\\';
	size_t len = temp.len;
	while (len > 1 && is_separator(temp.p[len - 1]))
	{
		--len;
	}
	remove_abandoned(dd_string_make(storage, len), s->separator);
	uint8_t random[SCRATCH_RANDOM_DIGITS / 2];
	if (!DD_EXPECT_OK(t, sys_random_bytes(dd_slice_u8_make(random, sizeof random), NULL)))
	{
		return false;
	}
	char name[sizeof scratch_prefix + SCRATCH_RANDOM_DIGITS];
	memcpy(name, scratch_prefix, sizeof scratch_prefix - 1);
	static const char hex[] = "0123456789abcdef";
	for (size_t i = 0; i < sizeof random; ++i)
	{
		name[sizeof scratch_prefix - 1 + i * 2] = hex[random[i] >> 4];
		name[sizeof scratch_prefix - 1 + i * 2 + 1] = hex[random[i] & 15];
	}
	name[sizeof name - 1] = '\0';
	const dd_string root = join(dd_string_make(storage, len), s->separator, name,
	                            dd_slice_u8_make((uint8_t*)s->root, sizeof s->root));
	if (!DD_EXPECT(t, root.len != 0) || !DD_EXPECT_OK(t, sys_dir_create(root, NULL)))
	{
		return false;
	}
	s->len = root.len;
	s->made = true;
	return true;
}

void dos_scratch_remove(dos_scratch* s)
{
	if (s->made)
	{
		uint8_t storage[DOS_SCRATCH_PATH_MAX];
		memcpy(storage, s->root, s->len);
		remove_tree(dd_slice_u8_make(storage, sizeof storage), s->len, s->separator, 0);
		s->made = false;
	}
}

dd_string dos_scratch_path(const dos_scratch* s, const char* relative, dd_slice_u8 storage)
{
	return join(root_of(s), s->separator, relative, storage);
}

bool dos_scratch_make_folder(dd_test* t, const dos_scratch* s, const char* relative)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	const dd_string path = dos_scratch_path(s, relative, dd_slice_u8_make(storage, sizeof storage));
	return DD_EXPECT(t, path.len != 0) && DD_EXPECT_OK(t, sys_dir_create(path, NULL));
}

bool dos_scratch_write(dd_test* t, const dos_scratch* s, const char* relative, const char* text)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	const dd_string path = dos_scratch_path(s, relative, dd_slice_u8_make(storage, sizeof storage));
	if (!DD_EXPECT(t, path.len != 0))
	{
		return false;
	}
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, 0, false};
	sys_file file;
	memset(&file, 0, sizeof file);
	if (!DD_EXPECT_OK(t, sys_file_open(path, mode, &file, NULL)))
	{
		return false;
	}
	const dd_view_u8 bytes = dd_string_bytes(dd_string_cstr(text));
	size_t done = 0;
	const dd_status status = bytes.len != 0 ? sys_file_write_at(&file, 0, bytes, &done, NULL) : DD_OK;
	sys_file_close(&file);
	return DD_EXPECT_OK(t, status) && DD_EXPECT_EQ_U64(t, bytes.len, done);
}

static bool info_of(const dos_scratch* s, const char* relative, sys_file_info* info)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	const dd_string path = dos_scratch_path(s, relative, dd_slice_u8_make(storage, sizeof storage));
	return path.len != 0 && sys_path_info(path, info, NULL) == DD_OK;
}

bool dos_scratch_is_file(const dos_scratch* s, const char* relative)
{
	sys_file_info info;
	return info_of(s, relative, &info) && info.kind == SYS_KIND_FILE;
}

bool dos_scratch_is_folder(const dos_scratch* s, const char* relative)
{
	sys_file_info info;
	return info_of(s, relative, &info) && info.kind == SYS_KIND_DIRECTORY;
}

bool dos_scratch_exists(const dos_scratch* s, const char* relative)
{
	sys_file_info info;
	return info_of(s, relative, &info);
}

static uint8_t lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

typedef enum name_test
{
	NAME_IGNORING_CASE,
	NAME_EXACTLY,
	NAME_PREFIX
} name_test;

static bool name_passes(dd_string entry, const char* name, name_test test)
{
	const size_t n = strlen(name);
	switch (test)
	{
	case NAME_IGNORING_CASE:
		if (entry.len != n)
		{
			return false;
		}
		for (size_t i = 0; i < n; ++i)
		{
			if (lower(entry.p[i]) != lower((uint8_t)name[i]))
			{
				return false;
			}
		}
		return true;
	case NAME_EXACTLY: return entry.len == n && memcmp(entry.p, name, n) == 0;
	case NAME_PREFIX: return entry.len >= n && memcmp(entry.p, name, n) == 0;
	}
	return false;
}

/* The entries of the folder relative whose names pass the test. */
static uint32_t count_entries(const dos_scratch* s, const char* relative, const char* name, name_test test)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	const dd_string path = dos_scratch_path(s, relative, dd_slice_u8_make(storage, sizeof storage));
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	if (path.len == 0 || sys_dir_open(path, &it, NULL) != DD_OK)
	{
		return 0;
	}
	uint32_t count = 0;
	for (;;)
	{
		uint8_t names[SCRATCH_NAME_MAX];
		sys_dir_entry entry;
		sys_dir_entries entries = {&entry, 1};
		size_t found = 0;
		if (sys_dir_next(&it, entries, dd_slice_u8_make(names, sizeof names), &found, NULL) != DD_OK || found == 0)
		{
			break;
		}
		count += entry.name.len != 0 && name_passes(entry.name, name, test) ? 1u : 0u;
	}
	sys_dir_close(&it);
	return count;
}

uint32_t dos_scratch_count_named(const dos_scratch* s, const char* relative, const char* name)
{
	return count_entries(s, relative, name, NAME_IGNORING_CASE);
}

bool dos_scratch_has_spelling(const dos_scratch* s, const char* relative, const char* name)
{
	return count_entries(s, relative, name, NAME_EXACTLY) != 0;
}

uint32_t dos_scratch_count_prefixed(const dos_scratch* s, const char* relative, const char* prefix)
{
	return count_entries(s, relative, prefix, NAME_PREFIX);
}

dd_status dos_scratch_age(const dos_scratch* s, const char* relative, int64_t seconds)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	const dd_string path = dos_scratch_path(s, relative, dd_slice_u8_make(storage, sizeof storage));
	sys_file_info info;
	const dd_status status = sys_path_info(path, &info, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	return sys_path_set_times(path, SYS_TIME_UNSET, info.modified - seconds * INT64_C(10000000), SYS_TIME_UNSET, NULL);
}

dd_status dos_scratch_read(const dos_scratch* s, const char* relative, dd_slice_u8 out, size_t* size)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	const dd_string path = dos_scratch_path(s, relative, dd_slice_u8_make(storage, sizeof storage));
	return sys_file_read_all(path, out, size, NULL);
}
