// libdos by Zac Walker
//
// The folder host resolves guest paths under the mounted directory without following links below it. This is not a
// security sandbox: the checks and the opens are separate calls. DOS
// knows each entry by a name of eight characters and three, in upper case: its own, or for a longer one an alias as
// Windows makes them (LONGFI~1.TEX). A name is found whatever case the host spells it in, by its alias or by its long
// name, and a directory is listed in the order Windows lists one. Every system call goes through libdesktop's sys
// layer, which is the only part of libdos that knows the operating system.

#include "libdos/folder-host.h"

#include "dos-base.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/sys/time.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	DOS_FOLDER_MAX_FILES = 64,
	DOS_FOLDER_MAX_SEARCHES = 32,
	// The longest name the system holds, in bytes. A name longer than this is not matched.
	DOS_FOLDER_NAME_MAX = 1024,
	// The largest number an alias takes: ~999999 keeps every alias within eight characters and an extension of three.
	DOS_FOLDER_MAX_ALIAS = 999999,
	// What FindFirstFile makes of a DOS pattern's wildcards: a * before a dot, each ?, and a dot before a wildcard or
	// at the end. None of them is a character a DOS name can hold.
	DOS_FOLDER_STAR = '<',
	DOS_FOLDER_QM = '>',
	DOS_FOLDER_DOT = '"',
	DOS_FOLDER_DIRECTORY_BIT = 0x10,
	// The free space reported when the system cannot say how much the drive has, and the most a 32-bit count holds.
	DOS_FOLDER_FREE_SPACE = 0x02000000,
	DOS_FOLDER_MAX_FREE_SPACE = 0x7fffffff,
	// The pieces a listing and a search take from the host's allocator, and the buffer a copy goes through.
	DOS_FOLDER_LISTING_CHUNK = 16384,
	DOS_FOLDER_SEARCH_CHUNK = 4096,
	DOS_FOLDER_COPY_BUFFER = 16384
};

// sys's times count 100-nanosecond intervals from 1601-01-01; 134774 days lie between that date and 1970-01-01.
static const int64_t ticks_per_second = INT64_C(10000000);
static const int64_t epoch_days = INT64_C(134774);

// A host path in storage of its own: its text, with a NUL after it.
typedef struct folder_path
{
	size_t len;
	char text[DOS_FOLDER_PATH_MAX];
} folder_path;

// A name DOS knows an entry by - eight characters, a dot and three, in upper case - NUL-terminated; empty for none.
typedef struct folder_name
{
	char text[13];
} folder_name;

typedef struct folder_file
{
	sys_file file;     /* zeroed while the slot is free */
	uint64_t position; /* where the next read or write starts */
	bool written;      /* the first write archives the file */
	folder_path path;  /* the host path it was opened by */
} folder_file;

typedef enum folder_kind
{
	FOLDER_ENTRY,  /* an entry of the folder, by its name on the host */
	FOLDER_SELF,   /* "." */
	FOLDER_PARENT, /* ".." */
} folder_kind;

typedef struct folder_match
{
	folder_name dos; /* the name DOS shows */
	folder_kind kind;
	dd_string host; /* the entry's name on the host, in the search's arena */
} folder_match;

typedef struct folder_matches
{
	folder_match* p;
	size_t len;
} folder_matches;

typedef struct folder_search
{
	bool used;
	dd_arena arena; /* the folder searched and the matches: freed when the search ends */
	dd_string dir;  /* NUL-terminated in the arena */
	size_t parent_length;
	folder_matches matches;
	size_t next;
} folder_search;

struct dos_folder_host
{
	folder_path root;   /* the drive's folder on the host, in normal form */
	size_t root_prefix; /* the root's drive or server, and the separator that roots it: "/", "C:\" */
	bool windows;       /* the host's paths are Windows paths */
	bool verbose;
	void* owner;
	dos_folder_log_fn* logger;
	const dd_allocator* alloc; /* where listings and searches take their memory */
	size_t block_size;         /* the bytes dos_folder_host_create took */
	folder_file files[DOS_FOLDER_MAX_FILES];
	folder_search searches[DOS_FOLDER_MAX_SEARCHES];
};

// A path the host has found for a DOS path: the host path as far as it is found, and the DOS name of its last component.
typedef struct folder_where
{
	folder_path path;
	folder_name name;
	bool found;       /* every component is there */
	bool usable;      /* false for a path the host cannot take: too long, or a folder on the way that will not list */
	dd_status status; /* why a folder on the way would not list, for a path that is not usable; else DD_OK */
} folder_where;

// One entry of a folder as DOS sees it.
typedef struct folder_entry
{
	dd_string name;  /* the host name, in the listing's arena */
	dd_string upper; /* the host name in upper case, in the listing's arena: as long as name */
	uint32_t kind;   /* sys_kind */
	folder_name dos; /* the 8.3 name DOS knows it by; empty for one that has none */
} folder_entry;

typedef struct folder_entries
{
	folder_entry* p;
	size_t len;
} folder_entries;

// A folder's listing: its entries in the order Windows lists them, and their names, in an arena of its own.
typedef struct folder_listing
{
	dd_arena arena;
	folder_entries entries;
	size_t cap; /* the entries there is room for */
} folder_listing;

// A key of a small hash table of DOS names.
typedef struct folder_slot
{
	folder_name key;
	uint32_t value;
	bool used;
} folder_slot;

// A hash table of DOS names: its length a power of two, and more than twice the keys it holds.
typedef struct folder_slots
{
	folder_slot* p;
	size_t len;
} folder_slots;

// A match picked out of a listing, before the search copies it.
typedef struct folder_pending
{
	folder_kind kind;
	folder_name dos;
	dd_string host;
} folder_pending;

// The matches a search picks, in room for as many as it can.
typedef struct folder_pendings
{
	folder_pending* p;
	size_t len;
	size_t cap;
} folder_pendings;

static dd_string path_text(const folder_path* p)
{
	return dos_string_make((const uint8_t*)p->text, p->len);
}

static dd_string name_text(const folder_name* n)
{
	return dd_string_cstr(n->text);
}

/* ---- Names ---------------------------------------------------------------------------------------------------- */

static uint8_t folder_upper(uint8_t c)
{
	return c >= 'a' && c <= 'z' ? (uint8_t)(c - 'a' + 'A') : c;
}

// Whether a character a DOS name can hold, in upper case.
static bool dos_char(uint8_t c)
{
	return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || (c != 0 && strchr("!#$%&'()-@^_`{}~", c) != NULL);
}

// What DOS cannot keep of a long name: its spaces and dots, and the continuation bytes of a character of several bytes.
static bool skipped_by_dos(uint8_t c)
{
	return c == ' ' || c == '.' || (c & 0xc0) == 0x80;
}

static char dos_mapped(uint8_t c)
{
	return dos_char(c) ? (char)c : '_';
}

// Whether an upper-case name is one DOS uses as it is: one to eight characters, then a dot and one to three more, or
// nothing.
static bool is_dos_name(dd_string name)
{
	size_t dot = name.len;
	for (size_t i = 0; i < name.len; ++i)
	{
		if (name.p[i] == '.')
		{
			dot = i;
			break;
		}
	}
	const size_t extension = dot == name.len ? 0 : name.len - dot - 1;
	if (dot == 0 || dot > 8 || extension > 3 || (dot != name.len && extension == 0))
	{
		return false;
	}
	for (size_t i = 0; i < name.len; ++i)
	{
		if (i != dot && !dos_char(name.p[i]))
		{
			return false;
		}
	}
	return true;
}

// The alias Windows makes for a long name: the first characters DOS can use, ~ and a number, and the first three of
// the extension - fewer of the name once the number has more digits.
static bool alias_for(dd_string name, uint32_t number, folder_name* out)
{
	if (number > DOS_FOLDER_MAX_ALIAS)
	{
		return false;
	}
	char tail[12];
	const int tail_len = snprintf(tail, sizeof tail, "~%" PRIu32, number);
	if (tail_len <= 0 || (size_t)tail_len >= sizeof tail)
	{
		return false;
	}
	const size_t keep = (size_t)tail_len < 8 ? 8 - (size_t)tail_len : 1;

	size_t first = 0;
	while (first < name.len && (name.p[first] == ' ' || name.p[first] == '.'))
	{
		++first;
	}
	size_t dot = name.len;
	for (size_t i = name.len; i > first; --i)
	{
		if (name.p[i - 1] == '.')
		{
			dot = i - 1;
			break;
		}
	}

	char base[8];
	size_t base_len = 0;
	for (size_t i = first; i < dot && base_len < keep; ++i)
	{
		if (!skipped_by_dos(name.p[i]))
		{
			base[base_len++] = dos_mapped(name.p[i]);
		}
	}
	if (base_len == 0)
	{
		base[base_len++] = '_';
	}

	char extension[3];
	size_t extension_len = 0;
	if (dot < name.len)
	{
		for (size_t i = dot + 1; i < name.len && extension_len < 3; ++i)
		{
			if (!skipped_by_dos(name.p[i]))
			{
				extension[extension_len++] = dos_mapped(name.p[i]);
			}
		}
	}

	size_t n = 0;
	memcpy(out->text, base, base_len);
	n = base_len;
	memcpy(out->text + n, tail, (size_t)tail_len);
	n += (size_t)tail_len;
	if (extension_len != 0)
	{
		out->text[n++] = '.';
		memcpy(out->text + n, extension, extension_len);
		n += extension_len;
	}
	out->text[n] = 0;
	return true;
}

// The DOS name of an upper-case host name: itself when DOS uses it as it is, else its first alias.
static void dos_name_of(dd_string upper, folder_name* out)
{
	if (is_dos_name(upper))
	{
		memcpy(out->text, upper.p, upper.len);
		out->text[upper.len] = 0;
	}
	else
	{
		(void)alias_for(upper, 1, out); /* the first alias always fits */
	}
}

// A pattern as FindFirstFile reads it, in the wildcards above: as long as the name it came from, or the one '*' of *.*.
typedef struct folder_pattern
{
	size_t len;
	char text[DOS_FOLDER_NAME_MAX];
} folder_pattern;

// FindFirstFile's reading of a pattern, written in the wildcards above: *.* is everything, and otherwise ? is one
// character or none at a dot or the end, *. is a name with no extension, and .* or .? any extension or none. wanted is
// at most DOS_FOLDER_NAME_MAX bytes.
static void translate_pattern(dd_string wanted, folder_pattern* out)
{
	DOS_CHECK(wanted.len <= sizeof out->text);
	if (dd_string_eq(wanted, (dd_string)DD_STR("*.*")))
	{
		out->text[0] = '*';
		out->len = 1;
		return;
	}
	if (wanted.len != 0)
	{
		memcpy(out->text, wanted.p, wanted.len);
	}
	out->len = wanted.len;
	char* text = out->text;
	for (size_t i = 0; i < out->len; ++i)
	{
		if (i > 0 && text[i] == '.' && text[i - 1] == '*')
		{
			text[i - 1] = DOS_FOLDER_STAR;
		}
		if (text[i] == '?' || text[i] == '*')
		{
			if (text[i] == '?')
			{
				text[i] = DOS_FOLDER_QM;
			}
			if (i > 0 && text[i - 1] == '.')
			{
				text[i - 1] = DOS_FOLDER_DOT;
			}
		}
	}
	if (out->len > 0 && text[out->len - 1] == '.')
	{
		text[out->len - 1] = DOS_FOLDER_DOT;
	}
}

// Whether a translated pattern matches a name. The positions a prefix of the pattern can end at are kept as a set, one
// pass per pattern character, so the work is bounded by the pattern and the name and does not depend on how the
// pattern branches.
static bool pattern_matches(const folder_pattern* pattern, dd_string name)
{
	if (name.len > DOS_FOLDER_NAME_MAX)
	{
		return false;
	}
	const size_t nlen = name.len;
	size_t dot = nlen; /* the name's last dot, or nlen for none */
	for (size_t i = 0; i < nlen; ++i)
	{
		if (name.p[i] == '.')
		{
			dot = i;
		}
	}

	uint8_t current[DOS_FOLDER_NAME_MAX + 1];
	uint8_t next[DOS_FOLDER_NAME_MAX + 1];
	memset(current, 0, sizeof current);
	current[0] = 1;
	for (size_t p = 0; p < pattern->len; ++p)
	{
		const char c = pattern->text[p];
		memset(next, 0, nlen + 1);
		if (c == '*' || c == DOS_FOLDER_STAR)
		{
			// Any characters; a * from before a dot stops at the name's last.
			size_t covered = 0; /* the first position not yet marked */
			for (size_t n = 0; n <= nlen; ++n)
			{
				if (current[n] == 0)
				{
					continue;
				}
				const size_t limit = (c == DOS_FOLDER_STAR && dot != nlen && dot >= n) ? dot : nlen;
				for (size_t k = n > covered ? n : covered; k <= limit; ++k)
				{
					next[k] = 1;
				}
				if (limit + 1 > covered)
				{
					covered = limit + 1;
				}
			}
		}
		else if (c == DOS_FOLDER_QM)
		{
			for (size_t n = 0; n <= nlen; ++n)
			{
				if (current[n] == 0)
				{
					continue;
				}
				if (n < nlen && name.p[n] != '.')
				{
					next[n + 1] = 1;
				}
				else
				{
					next[n] = 1;
				}
			}
		}
		else if (c == DOS_FOLDER_DOT)
		{
			for (size_t n = 0; n <= nlen; ++n)
			{
				if (current[n] == 0)
				{
					continue;
				}
				if (n < nlen && name.p[n] == '.')
				{
					next[n + 1] = 1;
				}
				else if (n == nlen)
				{
					next[n] = 1;
				}
			}
		}
		else
		{
			for (size_t n = 0; n < nlen; ++n)
			{
				if (current[n] != 0 && name.p[n] == (uint8_t)c)
				{
					next[n + 1] = 1;
				}
			}
		}
		memcpy(current, next, nlen + 1);
	}
	return current[nlen] != 0;
}

static bool has_wildcards(dd_string text)
{
	return text.len != 0 && (memchr(text.p, '*', text.len) != NULL || memchr(text.p, '?', text.len) != NULL);
}

// Whether a comes before b byte by byte, a prefix before what it starts.
static bool text_before(dd_string a, dd_string b)
{
	const size_t n = a.len < b.len ? a.len : b.len;
	const int c = n != 0 ? memcmp(a.p, b.p, n) : 0;
	return c != 0 ? c < 0 : a.len < b.len;
}

/* ---- Paths ---------------------------------------------------------------------------------------------------- */

static bool is_separator(char c, bool windows)
{
	return c == '/' || (windows && c == '\\');
}

static char separator_of(bool windows)
{
	return windows ? '\\' : '/';
}

// The length of a path's prefix: its drive, or the server and share of a UNC path, with the separator that roots it. Zero
// for a relative path.
static size_t prefix_length(dd_string path, bool windows)
{
	const uint8_t* p = path.p;
	const size_t len = path.len;
	if (!windows)
	{
		return len > 0 && p[0] == '/' ? 1 : 0;
	}
	if (len >= 2 && p[1] == ':')
	{
		return len >= 3 && is_separator((char)p[2], true) ? 3 : 2;
	}
	if (len >= 2 && is_separator((char)p[0], true) && is_separator((char)p[1], true))
	{
		size_t i = 2;
		for (uint32_t part = 0; part < 2; ++part)
		{
			while (i < len && !is_separator((char)p[i], true))
			{
				++i;
			}
			if (i < len)
			{
				++i;
			}
		}
		return i;
	}
	return len > 0 && is_separator((char)p[0], true) ? 1 : 0;
}

// A path in normal form, into out: the separators the host has, the components without . or empty names, .. applied,
// and no trailing separator but the one the prefix ends with. False if it does not fit.
static bool normal_path(dd_string in, bool windows, folder_path* out)
{
	const size_t len = in.len;
	const size_t prefix = prefix_length(in, windows);
	if (prefix >= sizeof out->text)
	{
		return false;
	}
	const char sep = separator_of(windows);
	char* text = out->text;
	size_t n = 0;
	for (; n < prefix; ++n)
	{
		text[n] = is_separator((char)in.p[n], windows) ? sep : (char)in.p[n];
	}
	size_t i = prefix;
	while (i < len)
	{
		while (i < len && is_separator((char)in.p[i], windows))
		{
			++i;
		}
		const size_t start = i;
		while (i < len && !is_separator((char)in.p[i], windows))
		{
			++i;
		}
		const size_t part = i - start;
		if (part == 0 || (part == 1 && in.p[start] == '.'))
		{
			continue;
		}
		if (part == 2 && in.p[start] == '.' && in.p[start + 1] == '.')
		{
			size_t k = n;
			while (k > prefix && text[k - 1] != sep)
			{
				--k;
			}
			n = k > prefix ? k - 1 : prefix;
			continue;
		}
		if (n > 0 && text[n - 1] != sep)
		{
			if (n + 1 >= sizeof out->text)
			{
				return false;
			}
			text[n++] = sep;
		}
		if (part >= sizeof out->text - n)
		{
			return false;
		}
		memcpy(text + n, in.p + start, part);
		n += part;
	}
	text[n] = 0;
	out->len = n;
	return true;
}

// A DOS path below the root, into out as its components separated by \. "." stays where it is, ".." goes up and is
// refused where it would climb out of the root, and a name loses the dots and spaces it ends in - unless it is the last
// of a pattern, where *. means something. A drive is left out. path is shorter than out holds, and what is written never
// longer than it.
static bool dos_split(dd_string path, bool pattern, folder_path* out)
{
	DOS_CHECK(path.len < sizeof out->text);
	const size_t len = path.len;
	const uint8_t* p = path.p;
	char* text = out->text;
	size_t n = 0;
	size_t i = len >= 2 && p[1] == ':' ? 2 : 0;
	for (;;)
	{
		while (i < len && (p[i] == '\\' || p[i] == '/'))
		{
			++i;
		}
		const size_t start = i;
		while (i < len && p[i] != '\\' && p[i] != '/')
		{
			if (p[i] == ':')
			{
				return false;
			}
			++i;
		}
		const bool last = i == len;
		size_t end = i;
		const size_t raw = end - start;
		const bool dot = raw == 1 && p[start] == '.';
		const bool dotdot = raw == 2 && p[start] == '.' && p[start + 1] == '.';
		if (!dot && !dotdot && !(pattern && last))
		{
			while (end > start && (p[end - 1] == '.' || p[end - 1] == ' '))
			{
				--end;
			}
		}

		if (dotdot)
		{
			if (n == 0)
			{
				return false;
			}
			while (n > 0 && text[n - 1] != '\\')
			{
				--n;
			}
			if (n > 0)
			{
				--n;
			}
		}
		else if (!dot && end > start)
		{
			if (n != 0)
			{
				text[n++] = '\\';
			}
			memcpy(text + n, p + start, end - start);
			n += end - start;
		}
		if (last)
		{
			break;
		}
	}
	text[n] = 0;
	out->len = n;
	return true;
}

// Adds a part to a path after a separator, unless the path ends with one. False, and nothing changed, if it does not fit.
static bool append_part(const dos_folder_host* h, folder_path* path, dd_string part)
{
	size_t n = path->len;
	const bool separate = n > 0 && !is_separator(path->text[n - 1], h->windows);
	if ((separate ? 1 : 0) + part.len >= sizeof path->text - n)
	{
		return false;
	}
	if (separate)
	{
		path->text[n++] = separator_of(h->windows);
	}
	if (part.len != 0)
	{
		memcpy(path->text + n, part.p, part.len);
	}
	n += part.len;
	path->text[n] = 0;
	path->len = n;
	return true;
}

// The length of the folder above a folder under the root: the root's own length for one just beneath it.
static size_t folder_parent_length(const dos_folder_host* h, dd_string path)
{
	const size_t root_length = h->root.len;
	size_t k = path.len;
	while (k > root_length && !is_separator((char)path.p[k - 1], h->windows))
	{
		--k;
	}
	return k > root_length ? k - 1 : root_length;
}

// The first length bytes of a path, into out.
static void path_prefix(const folder_path* path, size_t length, folder_path* out)
{
	DOS_CHECK(length <= path->len);
	memcpy(out->text, path->text, length);
	out->text[length] = 0;
	out->len = length;
}

// A host path held as a string, into out: false when it does not fit.
static bool path_from(dd_string text, folder_path* out)
{
	if (text.len >= sizeof out->text)
	{
		return false;
	}
	if (text.len != 0)
	{
		memcpy(out->text, text.p, text.len);
	}
	out->text[text.len] = 0;
	out->len = text.len;
	return true;
}

// The text of a DOS string up to its first zero byte, which is where the C string it replaced ended.
static size_t text_length(dd_string text)
{
	size_t n = 0;
	while (n < text.len && text.p[n] != 0)
	{
		++n;
	}
	return n;
}

// A DOS string's text, as dos_split splits it into out: false when it is too long or climbs out of the root.
static bool dos_parts(dd_string path, bool pattern, folder_path* out)
{
	const dd_string text = dos_string_sub(path, 0, text_length(path));
	return text.len < sizeof out->text && dos_split(text, pattern, out);
}

static dd_status current_folder(folder_path* out, dd_error* error)
{
	uint8_t storage[DOS_FOLDER_PATH_MAX];
	dd_string text = {NULL, 0};
	const dd_status status = sys_folder_path(SYS_FOLDER_CURRENT, dd_slice_u8_make(storage, sizeof storage), &text,
	                                         error);
	if (status != DD_OK)
	{
		return status;
	}
	if (!path_from(text, out))
	{
		return dd_fail(error, DD_TOO_LARGE, (dd_string)DD_STR("the current folder's path is too long"));
	}
	return DD_OK;
}

/* ---- The system ------------------------------------------------------------------------------------------------ */

// What a path names, with a link followed to what it reaches: a file by a handle on it, a folder by its listing. False
// if nothing is there.
static bool followed_info(dd_string path, sys_file_info* info)
{
	if (sys_path_info(path, info, NULL) != DD_OK)
	{
		return false;
	}
	if (info->kind != SYS_KIND_LINK)
	{
		return true;
	}
	const sys_open_mode mode = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, false};
	sys_file file = {0};
	const dd_status opened = sys_file_open(path, mode, &file, NULL);
	if (opened == DD_IS_DIRECTORY)
	{
		info->kind = SYS_KIND_DIRECTORY;
		info->size = 0;
		return true;
	}
	if (opened != DD_OK)
	{
		return false;
	}
	const dd_status described = sys_file_get_info(&file, info, NULL);
	sys_file_close(&file);
	return described == DD_OK;
}

static bool guest_kind(uint32_t kind)
{
	return kind == SYS_KIND_FILE || kind == SYS_KIND_DIRECTORY;
}

static dd_status guest_path_info(dd_string path)
{
	sys_file_info info;
	const dd_status status = sys_path_info(path, &info, NULL);
	return status == DD_OK && !guest_kind((uint32_t)info.kind) ? DD_ACCESS_DENIED : status;
}

static bool folder_is_directory(dd_string path)
{
	sys_file_info info;
	return followed_info(path, &info) && info.kind == SYS_KIND_DIRECTORY;
}

static bool folder_read_only(dd_string path)
{
	sys_file_info info;
	return followed_info(path, &info) && (info.attributes & SYS_ATTR_READ_ONLY) != 0;
}

// Splits a moment of local time - sys's ticks since 1601 - into the calendar fields, and the hundredths of a second.
static void wall_from_local(int64_t local, dos_wall_time* wall)
{
	int64_t seconds = local / ticks_per_second;
	int64_t rest = local % ticks_per_second;
	if (rest < 0)
	{
		rest += ticks_per_second;
		seconds -= 1;
	}
	int64_t days = seconds / 86400;
	int64_t of_day = seconds % 86400;
	if (of_day < 0)
	{
		of_day += 86400;
		days -= 1;
	}
	days -= epoch_days;               /* now days since 1970-01-01 */
	int64_t weekday = (days + 4) % 7; /* 1970-01-01 was a Thursday, 4 with Sunday as 0 */
	if (weekday < 0)
	{
		weekday += 7;
	}

	// Days since 1970 to a civil date (Howard Hinnant's algorithm).
	const int64_t z = days + 719468;
	const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
	const int64_t doe = z - era * 146097;
	const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
	const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
	const int64_t mp = (5 * doy + 2) / 153;
	const int64_t day = doy - (153 * mp + 2) / 5 + 1;
	const int64_t month = mp < 10 ? mp + 3 : mp - 9;
	const int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);

	wall->year = (uint16_t)year;
	wall->month = (uint8_t)month;
	wall->day = (uint8_t)day;
	wall->weekday = (uint8_t)weekday;
	wall->hour = (uint8_t)(of_day / 3600);
	wall->minute = (uint8_t)(of_day % 3600 / 60);
	wall->second = (uint8_t)(of_day % 60);
	wall->hundredths = (uint8_t)(rest / 100000);
}

// The DOS date and time of an instant, in local time; zero outside the years DOS can hold.
static void dos_times(int64_t utc, uint16_t* date, uint16_t* stamp)
{
	*date = 0;
	*stamp = 0;
	int64_t local = 0;
	if (sys_utc_to_local(utc, &local) != DD_OK)
	{
		return;
	}
	dos_wall_time wall;
	wall_from_local(local, &wall);
	if (wall.year < 1980 || wall.year > 2107)
	{
		return;
	}
	*date = (uint16_t)(((wall.year - 1980) << 9) | (wall.month << 5) | wall.day);
	*stamp = (uint16_t)((wall.hour << 11) | (wall.minute << 5) | (wall.second / 2));
}

static bool describe(dd_string path, const folder_name* name, dos_file_info* info)
{
	sys_file_info found;
	if (!followed_info(path, &found))
	{
		return false;
	}
	memset(info, 0, sizeof *info);
	_Static_assert(sizeof info->name == sizeof name->text, "a DOS name fills a file's information");
	// Only the name: what follows its NUL stays zero, as a program reading the DTA finds it.
	size_t name_len = 0;
	while (name_len < sizeof name->text - 1 && name->text[name_len] != 0)
	{
		++name_len;
	}
	memcpy(info->name, name->text, name_len);
	info->name[name_len] = 0;
	info->directory = found.kind == SYS_KIND_DIRECTORY;
	if (!info->directory)
	{
		info->size = found.size > 0xffffffffu ? 0xffffffffu : (uint32_t)found.size;
	}
	dos_times(found.modified, &info->dos_date, &info->dos_time);
	info->attributes = (uint8_t)((found.attributes & 0xff) | (info->directory ? DOS_FOLDER_DIRECTORY_BIT : 0));
	return true;
}

/* ---- Listing a folder ----------------------------------------------------------------------------------------- */

// The order Windows lists a folder in: by name ignoring case, then by name.
static bool entry_before(const folder_entry* a, const folder_entry* b)
{
	if (!dd_string_eq(a->upper, b->upper))
	{
		return text_before(a->upper, b->upper);
	}
	return text_before(a->name, b->name);
}

// A bottom-up merge sort through tmp, which holds as many entries: stable, and it never recurses on the size of the
// folder.
static void sort_entries(folder_entries a, folder_entries tmp)
{
	const size_t n = a.len;
	DOS_CHECK(tmp.len >= n);
	for (size_t width = 1; width < n; width *= 2)
	{
		for (size_t lo = 0; lo < n; lo += 2 * width)
		{
			const size_t mid = n - lo > width ? lo + width : n;
			const size_t hi = n - lo > 2 * width ? lo + 2 * width : n;
			size_t i = lo;
			size_t j = mid;
			size_t k = lo;
			while (i < mid && j < hi)
			{
				tmp.p[k++] = entry_before(&a.p[j], &a.p[i]) ? a.p[j++] : a.p[i++];
			}
			while (i < mid)
			{
				tmp.p[k++] = a.p[i++];
			}
			while (j < hi)
			{
				tmp.p[k++] = a.p[j++];
			}
		}
		memcpy(a.p, tmp.p, n * sizeof *a.p);
	}
}

static size_t slot_capacity(size_t count)
{
	size_t cap = 2;
	while (cap < 2 * count + 2)
	{
		cap *= 2;
	}
	return cap;
}

static uint32_t name_hash(const folder_name* key)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < sizeof key->text && key->text[i] != 0; ++i)
	{
		h ^= (uint8_t)key->text[i];
		h *= 16777619u;
	}
	return h;
}

// The slot holding key, or the empty one it would go in: there is always one, as the table is never half full.
static folder_slot* slot_for(folder_slots table, const folder_name* key)
{
	size_t i = name_hash(key) & (table.len - 1);
	for (;;)
	{
		folder_slot* s = &table.p[i];
		if (!s->used || strcmp(s->key.text, key->text) == 0)
		{
			return s;
		}
		i = (i + 1) & (table.len - 1);
	}
}

// Adds key to a set of names: false if it was there already.
static bool slot_add(folder_slots table, const folder_name* key)
{
	folder_slot* s = slot_for(table, key);
	if (s->used)
	{
		return false;
	}
	s->used = true;
	s->key = *key;
	s->value = 0;
	return true;
}

// Gives every entry the name DOS knows it by, in the listing's order. A name DOS can use keeps it - the first of several
// that differ only in case - and the others are given aliases in turn.
static bool assign_dos_names(folder_listing* l)
{
	const size_t cap = slot_capacity(l->entries.len);
	const folder_slots taken = {dd_arena_array(&l->arena, cap, sizeof(folder_slot), _Alignof(folder_slot)), cap};
	const folder_slots numbered = {dd_arena_array(&l->arena, cap, sizeof(folder_slot), _Alignof(folder_slot)), cap};
	if (taken.p == NULL || numbered.p == NULL)
	{
		return false;
	}

	for (size_t i = 0; i < l->entries.len; ++i)
	{
		folder_entry* e = &l->entries.p[i];
		if (!is_dos_name(e->upper))
		{
			continue;
		}
		folder_name text = {{0}};
		dos_name_of(e->upper, &text);
		if (slot_add(taken, &text))
		{
			e->dos = text;
		}
	}

	// Each alias for a name goes after the last one given for it.
	for (size_t i = 0; i < l->entries.len; ++i)
	{
		folder_entry* e = &l->entries.p[i];
		if (e->dos.text[0] != 0)
		{
			continue;
		}
		folder_name key = {{0}};
		(void)alias_for(e->upper, 1, &key); /* the first alias always fits */
		folder_slot* last = slot_for(numbered, &key);
		if (!last->used)
		{
			last->used = true;
			last->key = key;
			last->value = 0;
		}
		uint32_t number = last->value;
		folder_name alias = {{0}};
		bool named = false;
		do
		{
			named = number < DOS_FOLDER_MAX_ALIAS && alias_for(e->upper, ++number, &alias);
		} while (named && !slot_add(taken, &alias));
		last->value = number;
		if (named)
		{
			e->dos = alias;
		}
	}
	return true;
}

// Adds an entry the system listed: its name and its upper-case form, copied into the listing's arena.
static bool listing_add(folder_listing* l, const sys_dir_entry* entry)
{
	if (l->entries.len == l->cap)
	{
		const size_t cap = l->cap != 0 ? l->cap * 2 : 64;
		size_t old_size = 0;
		size_t new_size = 0;
		if (!dd_mul_size(l->cap, sizeof(folder_entry), &old_size) || !dd_mul_size(cap, sizeof(folder_entry), &new_size))
		{
			return false;
		}
		folder_entry* grown = dd_arena_grow(&l->arena, l->entries.p, old_size, new_size, _Alignof(folder_entry));
		if (grown == NULL)
		{
			return false;
		}
		l->entries.p = grown;
		l->cap = cap;
	}
	const dd_string name = dd_arena_string(&l->arena, entry->name);
	const dd_slice_u8 upper = dd_arena_bytes(&l->arena, name.len);
	if (name.p == NULL || (name.len != 0 && upper.p == NULL))
	{
		return false;
	}
	for (size_t j = 0; j < name.len; ++j)
	{
		upper.p[j] = folder_upper(name.p[j]);
	}
	folder_entry* e = &l->entries.p[l->entries.len++];
	e->name = name;
	e->upper = dos_string_make(upper.p, upper.len);
	e->kind = (uint32_t)entry->info.kind;
	e->dos.text[0] = 0;
	return true;
}

// Lists a folder, one entry at a time from the system, into an arena on the host's allocator: DD_NOT_DIRECTORY for a
// path that is not a folder, DD_NO_MEMORY when the allocator refuses, or the system's failure. The listing is closed with
// listing_close whether or not it opened.
static dd_status listing_open(const dos_folder_host* h, dd_string dir, folder_listing* l)
{
	memset(l, 0, sizeof *l);
	dd_arena_init_growable(&l->arena, h->alloc, DOS_FOLDER_LISTING_CHUNK);
	sys_dir_iter it;
	memset(&it, 0, sizeof it);
	dd_status status = sys_dir_open(dir, &it, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	// One entry a call: a name the system can hold fits in the storage, so a call never answers DD_TOO_SMALL.
	uint8_t storage[DOS_FOLDER_NAME_MAX];
	for (;;)
	{
		sys_dir_entry entry;
		sys_dir_entries entries = {&entry, 1};
		size_t found = 0;
		status = sys_dir_next(&it, entries, dd_slice_u8_make(storage, sizeof storage), &found, NULL);
		if (status != DD_OK || found == 0)
		{
			break;
		}
		if (!listing_add(l, &entry))
		{
			status = DD_NO_MEMORY;
			break;
		}
	}
	sys_dir_close(&it);
	if (status != DD_OK)
	{
		return status;
	}
	if (l->entries.len == 0)
	{
		return DD_OK;
	}
	const folder_entries tmp = {dd_arena_array(&l->arena, l->entries.len, sizeof(folder_entry), _Alignof(folder_entry)),
	                            l->entries.len};
	if (tmp.p == NULL)
	{
		return DD_NO_MEMORY;
	}
	sort_entries(l->entries, tmp);
	return assign_dos_names(l) ? DD_OK : DD_NO_MEMORY;
}

static void listing_close(folder_listing* l)
{
	dd_arena_free(&l->arena);
	memset(l, 0, sizeof *l);
}
/* ---- Locating a DOS path -------------------------------------------------------------------------------------- */

static void root_name(const dos_folder_host* h, folder_name* out)
{
	size_t start = h->root.len;
	while (start > h->root_prefix && !is_separator(h->root.text[start - 1], h->windows))
	{
		--start;
	}
	uint8_t upper[DOS_FOLDER_NAME_MAX];
	size_t n = h->root.len - start;
	if (n > sizeof upper)
	{
		n = sizeof upper;
	}
	for (size_t i = 0; i < n; ++i)
	{
		upper[i] = folder_upper((uint8_t)h->root.text[start + i]);
	}
	dos_name_of(dos_string_make(upper, n), out);
}

// Adds a name the path does not have, as spelt.
static void add_spelled(const dos_folder_host* h, folder_where* where, dd_string part)
{
	where->found = false;
	if (!append_part(h, &where->path, part))
	{
		where->usable = false;
	}
}

static void refuse_part(folder_where* where, dd_status status)
{
	where->found = false;
	where->usable = false;
	where->status = status;
}

// Finds one component of a path that is there so far: by its own name when DOS spells it so, else in the folder's
// listing by its DOS name, then by its long name, whatever the case.
static void locate_part(const dos_folder_host* h, folder_where* where, dd_string part)
{
	const size_t n = part.len;
	if (n > DOS_FOLDER_NAME_MAX)
	{
		refuse_part(where, DD_TOO_LARGE);
		return;
	}
	uint8_t wanted_text[DOS_FOLDER_NAME_MAX + 1];
	for (size_t i = 0; i < n; ++i)
	{
		wanted_text[i] = folder_upper(part.p[i]);
	}
	wanted_text[n] = 0;
	const dd_string wanted = dos_string_make(wanted_text, n);

	// The usual case costs one look: a name DOS can use, spelt as DOS spells it. A name with a ~ may be an alias Windows
	// made, which need not be the one this host would make.
	if (is_dos_name(wanted) && dd_string_eq(part, wanted) && memchr(wanted_text, '~', n) == NULL)
	{
		folder_path candidate = where->path;
		if (append_part(h, &candidate, part))
		{
			const dd_status status = guest_path_info(path_text(&candidate));
			if (status == DD_OK)
			{
				where->path = candidate;
				memcpy(where->name.text, wanted_text, n + 1);
				return;
			}
			if (status != DD_NOT_FOUND && status != DD_NOT_DIRECTORY)
			{
				refuse_part(where, status);
				return;
			}
		}
	}

	folder_listing list;
	const dd_status listed = listing_open(h, path_text(&where->path), &list);
	uint8_t host_text[DOS_FOLDER_NAME_MAX];
	dd_string host_name = dos_string_make(NULL, 0);
	folder_name dos_text = {{0}};
	bool matched = false;
	if (listed == DD_OK)
	{
		const folder_entry* hit = NULL;
		for (size_t i = 0; hit == NULL && i < list.entries.len; ++i)
		{
			const folder_entry* e = &list.entries.p[i];
			if (e->dos.text[0] != 0 && dd_string_eq(name_text(&e->dos), wanted))
			{
				hit = e;
			}
		}
		for (size_t i = 0; hit == NULL && i < list.entries.len; ++i)
		{
			if (dd_string_eq(list.entries.p[i].upper, wanted))
			{
				hit = &list.entries.p[i];
			}
		}
		if (hit != NULL && hit->name.len > 0 && hit->name.len <= sizeof host_text)
		{
			memcpy(host_text, hit->name.p, hit->name.len);
			host_name = dos_string_make(host_text, hit->name.len);
			dos_text = hit->dos;
			matched = true;
		}
	}
	listing_close(&list);

	// A folder that is not there to list holds nothing, so the name is new; one that will not list could hold it under
	// another spelling, so the path cannot be taken.
	if (listed != DD_OK && listed != DD_NOT_FOUND && listed != DD_NOT_DIRECTORY)
	{
		refuse_part(where, listed);
		return;
	}
	if (!matched)
	{
		add_spelled(h, where, part);
		if (where->usable)
		{
			const dd_status status = guest_path_info(path_text(&where->path));
			if (status != DD_NOT_FOUND && status != DD_NOT_DIRECTORY)
			{
				refuse_part(where, status == DD_OK ? DD_ACCESS_DENIED : status);
			}
		}
		return;
	}
	if (!append_part(h, &where->path, host_name))
	{
		where->found = false;
		where->usable = false;
		return;
	}
	const dd_status status = guest_path_info(path_text(&where->path));
	if (status != DD_OK)
	{
		refuse_part(where, status);
		return;
	}
	where->name = dos_text;
}

// A path's components, from the root down - parts holds them separated by \ - each found as locate_part finds it, and
// the first that is not spelt as given for the rest.
static void folder_locate(const dos_folder_host* h, dd_string parts, folder_where* where)
{
	where->path = h->root;
	root_name(h, &where->name);
	where->found = true;
	where->usable = true;
	where->status = DD_OK;
	size_t i = 0;
	while (i < parts.len)
	{
		const size_t start = i;
		while (i < parts.len && parts.p[i] != '\\')
		{
			++i;
		}
		const dd_string part = dos_string_sub(parts, start, i - start);
		if (i < parts.len)
		{
			++i;
		}
		if (part.len == 0)
		{
			continue;
		}
		if (where->found)
		{
			locate_part(h, where, part);
		}
		else
		{
			add_spelled(h, where, part);
		}
		if (!where->usable)
		{
			return;
		}
	}
}

// Where a DOS path leads on the host, from a DOS string: false for one the host cannot take.
static bool folder_place(const dos_folder_host* h, dd_string path, folder_where* where)
{
	where->status = DD_OK;
	folder_path parts;
	if (!dos_parts(path, false, &parts))
	{
		return false;
	}
	folder_locate(h, path_text(&parts), where);
	return where->usable;
}

// What a call answers for a path the host could not take: why a folder on the way would not list, else its own answer.
static dd_status unplaced(const folder_where* where, dd_status otherwise)
{
	return where->status != DD_OK ? where->status : otherwise;
}
/* ---- Files ---------------------------------------------------------------------------------------------------- */

static folder_file* file_at(dos_folder_host* h, uint32_t handle)
{
	if (handle >= DOS_FOLDER_MAX_FILES || h->files[handle].file.native == 0)
	{
		return NULL;
	}
	return &h->files[handle];
}

// The first free slot, in *slot; false when every one is open.
static bool free_file(const dos_folder_host* h, uint32_t* slot)
{
	for (uint32_t i = 0; i < DOS_FOLDER_MAX_FILES; ++i)
	{
		if (h->files[i].file.native == 0)
		{
			*slot = i;
			return true;
		}
	}
	return false;
}

static void keep_file(dos_folder_host* h, uint32_t slot, sys_file file, const folder_where* where)
{
	folder_file* f = &h->files[slot];
	f->file = file;
	f->position = 0;
	f->written = false;
	f->path = where->path;
}

// One line of the verbose log: what was done, to which DOS path, and the handle it got.
static void report(const dos_folder_host* h, const char* what, dd_string path, uint32_t handle)
{
	if (!h->verbose || h->logger == NULL)
	{
		return;
	}
	char line[DOS_FOLDER_PATH_MAX + 64];
	const size_t n = text_length(path);
	const int written = snprintf(line, sizeof line, "%s %.*s -> %" PRIu32, what, (int)n,
	                             path.p != NULL ? (const char*)path.p : "", handle);
	if (written < 0)
	{
		return;
	}
	const size_t length = (size_t)written < sizeof line ? (size_t)written : sizeof line - 1;
	h->logger(h->owner, dos_string_make((const uint8_t*)line, length));
}

// DOS's archive bit: a file written through the host is marked for archiving, which a POSIX system does not do for
// itself. Windows marks it on its own, so there the bit is already set.
static void mark_archive(folder_file* f)
{
	sys_file_info info;
	if (sys_file_get_info(&f->file, &info, NULL) != DD_OK || (info.attributes & SYS_ATTR_ARCHIVE) != 0)
	{
		return;
	}
	// The bit is set by name, so the name must still lead to this file: another file that has taken it is left alone.
	sys_file_info named;
	if (!followed_info(path_text(&f->path), &named) || named.kind != SYS_KIND_FILE || named.size != info.size ||
	    named.created != info.created)
	{
		return;
	}
	// A file system that keeps no archive bit leaves the file as it is, as DOS on one would.
	(void)sys_path_set_attributes(path_text(&f->path), info.attributes | SYS_ATTR_ARCHIVE, NULL);
}

static dd_status file_open(dos_folder_host* h, dd_string path, dos_open_access access, uint32_t* handle)
{
	folder_where where;
	uint32_t slot = 0;
	if (!folder_place(h, path, &where))
	{
		return unplaced(&where, DD_NOT_FOUND);
	}
	if (!where.found)
	{
		return DD_NOT_FOUND;
	}
	if (!free_file(h, &slot))
	{
		return DD_LIMIT;
	}

	// Some programs ask for write access to files that are read-only; they are opened to read rather than refused, as
	// are files the host will not let be written.
	const bool write = (access == DOS_OPEN_WRITE || access == DOS_OPEN_READ_WRITE) &&
	                   !folder_read_only(path_text(&where.path));
	const bool read = access != DOS_OPEN_WRITE || !write;
	sys_open_mode mode = {(read ? SYS_ACCESS_READ : 0u) | (write ? SYS_ACCESS_WRITE : 0u), SYS_OPEN_EXISTING,
	                      SYS_SHARE_ALL, 0, false};
	const dd_string text = path_text(&where.path);
	sys_file file = {0};
	dd_status status = sys_file_open(text, mode, &file, NULL);
	if (status != DD_OK)
	{
		if (!write)
		{
			return status;
		}
		mode.access = SYS_ACCESS_READ;
		status = sys_file_open(text, mode, &file, NULL);
		if (status != DD_OK)
		{
			return status;
		}
	}
	keep_file(h, slot, file, &where);
	report(h, "open", path, slot);
	*handle = slot;
	return DD_OK;
}

static dd_status file_create(dos_folder_host* h, dd_string path, uint8_t attributes, uint32_t* handle)
{
	folder_where where;
	uint32_t slot = 0;
	if (!folder_place(h, path, &where))
	{
		return unplaced(&where, DD_INVALID_ARGUMENT);
	}
	if (where.found && folder_read_only(path_text(&where.path)))
	{
		return DD_ACCESS_DENIED;
	}
	if (!free_file(h, &slot))
	{
		return DD_LIMIT;
	}
	const sys_open_mode mode = {SYS_ACCESS_READ | SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL,
	                            (uint32_t)attributes & (SYS_ATTR_READ_ONLY | SYS_ATTR_HIDDEN | SYS_ATTR_SYSTEM), false};
	sys_file file = {0};
	const dd_status status = sys_file_open(path_text(&where.path), mode, &file, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	keep_file(h, slot, file, &where);
	report(h, "create", path, slot);
	*handle = slot;
	return DD_OK;
}

static void file_close(dos_folder_host* h, uint32_t handle)
{
	folder_file* f = file_at(h, handle);
	if (f == NULL)
	{
		return;
	}
	sys_file_close(&f->file);
	f->position = 0;
	f->written = false;
	f->path.len = 0;
	f->path.text[0] = 0;
}

static dd_status file_read(dos_folder_host* h, uint32_t handle, dd_slice_u8 buffer, size_t* got)
{
	folder_file* f = file_at(h, handle);
	if (f == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t want = buffer.len < (size_t)INT32_MAX ? buffer.len : (size_t)INT32_MAX;
	size_t done = 0;
	const dd_status status = sys_file_read_at(&f->file, f->position, dd_slice_u8_make(buffer.p, want), &done, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	f->position += done;
	*got = done;
	return DD_OK;
}

static dd_status file_write(dos_folder_host* h, uint32_t handle, dd_view_u8 data, size_t* put)
{
	folder_file* f = file_at(h, handle);
	if (f == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t want = data.len < (size_t)INT32_MAX ? data.len : (size_t)INT32_MAX;
	size_t done = 0;
	const dd_status status = sys_file_write_at(&f->file, f->position, dd_view_u8_make(data.p, want), &done, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	f->position += done;
	if (done != 0 && !f->written)
	{
		f->written = true;
		mark_archive(f);
	}
	*put = done;
	return DD_OK;
}

// The result must be a position DOS can hold.
static dd_status file_seek(dos_folder_host* h, uint32_t handle, int32_t offset, dos_seek_origin origin,
                           uint32_t* position)
{
	folder_file* f = file_at(h, handle);
	if (f == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	int64_t base = 0;
	switch (origin)
	{
	case DOS_SEEK_START: base = 0; break;
	case DOS_SEEK_CURRENT: base = (int64_t)f->position; break;
	case DOS_SEEK_END:
	{
		uint64_t size = 0;
		const dd_status status = sys_file_size(&f->file, &size, NULL);
		if (status != DD_OK)
		{
			return status;
		}
		base = (int64_t)size;
		break;
	}
	}
	const int64_t target = base + offset;
	if (target < 0 || target > 0x7fffffff)
	{
		return DD_INVALID_ARGUMENT;
	}
	f->position = (uint64_t)target;
	*position = (uint32_t)target;
	return DD_OK;
}

static dd_status file_truncate(dos_folder_host* h, uint32_t handle)
{
	folder_file* f = file_at(h, handle);
	return f != NULL ? sys_file_set_size(&f->file, f->position, NULL) : DD_INVALID_ARGUMENT;
}

// DOS deletes neither a directory nor a read-only file.
static dd_status file_delete(dos_folder_host* h, dd_string path)
{
	folder_where where;
	sys_file_info info;
	if (!folder_place(h, path, &where))
	{
		return unplaced(&where, DD_NOT_FOUND);
	}
	if (!where.found || !followed_info(path_text(&where.path), &info))
	{
		return DD_NOT_FOUND;
	}
	if (info.kind != SYS_KIND_FILE)
	{
		return DD_IS_DIRECTORY;
	}
	if ((info.attributes & SYS_ATTR_READ_ONLY) != 0)
	{
		return DD_ACCESS_DENIED;
	}
	return sys_path_delete(path_text(&where.path), NULL);
}

// Whether path is at, or inside, the host path prefix - in any case on Windows, whose names are caseless.
static bool path_under(const dos_folder_host* h, const folder_path* path, const folder_path* prefix)
{
	if (path->len < prefix->len || (path->len > prefix->len && !is_separator(path->text[prefix->len], h->windows)))
	{
		return false;
	}
	for (size_t i = 0; i < prefix->len; ++i)
	{
		const char a = path->text[i];
		const char b = prefix->text[i];
		if (a != b && (!h->windows || folder_upper((uint8_t)a) != folder_upper((uint8_t)b)))
		{
			return false;
		}
	}
	return true;
}

// Open files keep the name they now have, so a write marks the archive bit of the file written rather than of whatever
// takes its old name.
static void follow_rename(dos_folder_host* h, const folder_path* from, const folder_path* to)
{
	for (uint32_t i = 0; i < DOS_FOLDER_MAX_FILES; ++i)
	{
		folder_file* f = &h->files[i];
		if (f->file.native == 0 || !path_under(h, &f->path, from))
		{
			continue;
		}
		folder_path moved = *to;
		const size_t rest = f->path.len - from->len;
		if (moved.len + rest >= sizeof moved.text)
		{
			// The new name does not fit: the archive bit is left alone rather than set on another file.
			f->written = true;
			continue;
		}
		memcpy(moved.text + moved.len, f->path.text + from->len, rest);
		moved.len += rest;
		moved.text[moved.len] = 0;
		f->path = moved;
	}
}

// Never over a file that is there.
static dd_status file_rename(dos_folder_host* h, dd_string from, dd_string to)
{
	folder_where source;
	folder_where target;
	if (!folder_place(h, from, &source))
	{
		return unplaced(&source, DD_NOT_FOUND);
	}
	if (!source.found)
	{
		return DD_NOT_FOUND;
	}
	if (!folder_place(h, to, &target))
	{
		return unplaced(&target, DD_INVALID_ARGUMENT);
	}
	if (target.found)
	{
		return DD_EXISTS;
	}
	const dd_status status = sys_path_rename(path_text(&source.path), path_text(&target.path), NULL);
	if (status == DD_OK)
	{
		follow_rename(h, &source.path, &target.path);
	}
	return status;
}

// The bytes of the file at from, written to out through buffer.
static dd_status copy_contents(dd_string from, const sys_file* out, dd_slice_u8 buffer)
{
	const sys_open_mode reading = {SYS_ACCESS_READ, SYS_OPEN_EXISTING, SYS_SHARE_ALL, 0, true};
	sys_file in = {0};
	dd_status status = sys_file_open(from, reading, &in, NULL);
	uint64_t offset = 0;
	while (status == DD_OK)
	{
		size_t got = 0;
		size_t put = 0;
		status = sys_file_read_at(&in, offset, buffer, &got, NULL);
		if (status != DD_OK || got == 0)
		{
			break;
		}
		status = sys_file_write_at(out, offset, dd_view_u8_make(buffer.p, got), &put, NULL);
		if (status == DD_OK && put != got)
		{
			status = DD_IO;
		}
		offset += got;
	}
	if (in.native != 0)
	{
		sys_file_close(&in);
	}
	return status;
}

// As Windows copies a file: its date and its attributes go with it, and the copy is marked for archiving. A read-only
// file is not copied over. The copy is made beside the target and renamed over it, so a file the target is linked to
// is never cut short, and a copy that fails leaves nothing behind.
static dd_status file_copy(dos_folder_host* h, dd_string from, dd_string to)
{
	folder_where source;
	folder_where target;
	if (!folder_place(h, from, &source))
	{
		return unplaced(&source, DD_NOT_FOUND);
	}
	if (!source.found)
	{
		return DD_NOT_FOUND;
	}
	if (!folder_place(h, to, &target))
	{
		return unplaced(&target, DD_INVALID_ARGUMENT);
	}
	if (dd_string_eq(path_text(&source.path), path_text(&target.path)))
	{
		return DD_EXISTS;
	}
	sys_file_info info;
	if (!followed_info(path_text(&source.path), &info) || info.kind != SYS_KIND_FILE)
	{
		return DD_NOT_FOUND;
	}
	sys_file_info there;
	if (target.found && followed_info(path_text(&target.path), &there) &&
	    (there.kind == SYS_KIND_DIRECTORY || (there.attributes & SYS_ATTR_READ_ONLY) != 0))
	{
		return DD_ACCESS_DENIED;
	}
	if (target.path.len <= h->root_prefix)
	{
		return DD_INVALID_ARGUMENT;
	}

	folder_path temp;
	path_prefix(&target.path, folder_parent_length(h, path_text(&target.path)), &temp);
	uint8_t random[4];
	dd_status status = sys_random_bytes(dd_slice_u8_make(random, sizeof random), NULL);
	if (status != DD_OK)
	{
		return status;
	}
	char name[32];
	(void)snprintf(name, sizeof name, "dos-copy-%02" PRIx8 "%02" PRIx8 "%02" PRIx8 "%02" PRIx8 ".tmp", random[0],
	               random[1], random[2], random[3]);
	if (!append_part(h, &temp, dd_string_cstr(name)))
	{
		return DD_TOO_LARGE;
	}
	const dd_string temp_text = path_text(&temp);

	dd_arena scratch;
	dd_arena_init_growable(&scratch, h->alloc, DOS_FOLDER_COPY_BUFFER + 64);
	uint8_t* buffer = dd_arena_alloc_uninit(&scratch, DOS_FOLDER_COPY_BUFFER, 1);
	if (buffer == NULL)
	{
		dd_arena_free(&scratch);
		return DD_NO_MEMORY;
	}
	const sys_open_mode create = {SYS_ACCESS_WRITE, SYS_CREATE_NEW, SYS_SHARE_ALL, 0, false};
	sys_file out = {0};
	status = sys_file_open(temp_text, create, &out, NULL);
	if (status == DD_OK)
	{
		status = copy_contents(path_text(&source.path), &out, dd_slice_u8_make(buffer, DOS_FOLDER_COPY_BUFFER));
		sys_file_close(&out);
		if (status == DD_OK)
		{
			status = sys_path_set_times(temp_text, SYS_TIME_UNSET, info.modified, SYS_TIME_UNSET, NULL);
		}
		if (status == DD_OK)
		{
			status = sys_path_set_attributes(temp_text, info.attributes | SYS_ATTR_ARCHIVE, NULL);
		}
		if (status == DD_OK)
		{
			status = sys_path_replace(temp_text, path_text(&target.path), NULL);
		}
		if (status != DD_OK)
		{
			// Nothing is left beside the target; a stage that will not go is no worse than the failure itself.
			(void)sys_path_delete(temp_text, NULL);
		}
	}
	dd_arena_free(&scratch);
	return status;
}

static dd_status file_info(dos_folder_host* h, dd_string path, dos_file_info* info)
{
	folder_where where;
	if (!folder_place(h, path, &where))
	{
		return unplaced(&where, DD_NOT_FOUND);
	}
	return where.found && describe(path_text(&where.path), &where.name, info) ? DD_OK : DD_NOT_FOUND;
}

static dd_status file_set_attributes(dos_folder_host* h, dd_string path, uint8_t attributes)
{
	folder_where where;
	if (!folder_place(h, path, &where))
	{
		return unplaced(&where, DD_NOT_FOUND);
	}
	if (!where.found)
	{
		return DD_NOT_FOUND;
	}
	return sys_path_set_attributes(path_text(&where.path), attributes, NULL);
}

/* ---- Searches ------------------------------------------------------------------------------------------------- */

static void search_close(folder_search* s)
{
	if (!s->used)
	{
		return;
	}
	dd_arena_free(&s->arena);
	memset(s, 0, sizeof *s);
}

// The host path of the match the search is at, and its DOS name, then the entry's information. DD_NOT_FOUND at the
// end, which closes the search.
static dd_status find_next(dos_folder_host* h, uint32_t slot, dos_file_info* info)
{
	if (slot >= DOS_FOLDER_MAX_SEARCHES || !h->searches[slot].used)
	{
		return DD_NOT_FOUND;
	}
	folder_search* s = &h->searches[slot];
	while (s->next < s->matches.len)
	{
		const folder_match* m = &s->matches.p[s->next++];
		folder_path path;
		bool ok = false;
		switch (m->kind)
		{
		case FOLDER_ENTRY: ok = path_from(s->dir, &path) && append_part(h, &path, m->host); break;
		case FOLDER_SELF: ok = path_from(s->dir, &path); break;
		case FOLDER_PARENT: ok = path_from(dos_string_sub(s->dir, 0, s->parent_length), &path); break;
		}
		if (ok && (m->kind != FOLDER_ENTRY || guest_path_info(path_text(&path)) == DD_OK) &&
		    describe(path_text(&path), &m->dos, info))
		{
			return DD_OK;
		}
	}
	search_close(&h->searches[slot]);
	return DD_NOT_FOUND;
}

static void add_pending(folder_pendings* pending, folder_kind kind, const folder_name* dos, dd_string host)
{
	DOS_CHECK(pending->len < pending->cap);
	folder_pending* p = &pending->p[pending->len++];
	p->kind = kind;
	p->dos = *dos;
	p->host = host;
}

// The search a pattern starts, its work in the arena it is given: the folder's "." and ".." come first, as a folder on
// Windows lists them, and then the entries in the order Windows lists them. A name is searched for on its own when it
// has no wildcard.
static dd_status find_start(dos_folder_host* h, dd_arena* work, dd_string pattern, uint8_t attributes, uint32_t* search,
                            dos_file_info* info)
{
	folder_path* parts = dd_arena_alloc_uninit(work, sizeof *parts, _Alignof(folder_path));
	if (parts == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (!dos_parts(pattern, true, parts) || parts->len == 0)
	{
		return DD_NOT_FOUND;
	}

	// The last component is the pattern, and the ones before it name the folder searched.
	size_t wanted_at = parts->len;
	while (wanted_at > 0 && parts->text[wanted_at - 1] != '\\')
	{
		--wanted_at;
	}
	const size_t wanted_len = parts->len - wanted_at;
	if (wanted_len == 0 || wanted_len > DOS_FOLDER_NAME_MAX)
	{
		return DD_NOT_FOUND;
	}
	for (size_t i = wanted_at; i < parts->len; ++i)
	{
		parts->text[i] = (char)folder_upper((uint8_t)parts->text[i]);
	}
	const dd_string all = path_text(parts);
	const dd_string wanted = dos_string_sub(all, wanted_at, wanted_len);

	folder_where dir;
	folder_locate(h, dos_string_sub(all, 0, wanted_at > 0 ? wanted_at - 1 : 0), &dir);
	if (!dir.usable)
	{
		return unplaced(&dir, DD_NOT_FOUND);
	}
	if (!dir.found || !folder_is_directory(path_text(&dir.path)))
	{
		return DD_NOT_FOUND;
	}

	uint32_t slot = DOS_FOLDER_MAX_SEARCHES;
	for (uint32_t i = 0; i < DOS_FOLDER_MAX_SEARCHES && slot == DOS_FOLDER_MAX_SEARCHES; ++i)
	{
		if (!h->searches[i].used)
		{
			slot = i;
		}
	}
	if (slot == DOS_FOLDER_MAX_SEARCHES)
	{
		return DD_LIMIT;
	}

	const bool directories = (attributes & DOS_FOLDER_DIRECTORY_BIT) != 0;
	const bool single = !has_wildcards(wanted) && wanted.p[wanted.len - 1] != '.';
	folder_listing list;
	memset(&list, 0, sizeof list);
	folder_pendings pending = {NULL, 0, 0};
	bool ok = true;

	folder_where one;
	if (single)
	{
		folder_locate(h, all, &one);
		if (!one.usable && one.status != DD_OK)
		{
			return one.status;
		}
		bool take = one.usable && one.found;
		sys_file_info there;
		if (take && !directories)
		{
			take = !(followed_info(path_text(&one.path), &there) && there.kind == SYS_KIND_DIRECTORY);
		}
		if (take)
		{
			pending.p = dd_arena_array(work, 1, sizeof *pending.p, _Alignof(folder_pending));
			ok = pending.p != NULL;
			if (ok)
			{
				pending.cap = 1;
				size_t at = dir.path.len;
				if (at > 0 && !is_separator(dir.path.text[at - 1], h->windows))
				{
					++at;
				}
				const dd_string host = path_text(&one.path);
				add_pending(&pending, FOLDER_ENTRY, &one.name, dos_string_sub(host, at, host.len - at));
			}
		}
	}
	else
	{
		folder_pattern expression;
		translate_pattern(wanted, &expression);
		const dd_status listed = listing_open(h, path_text(&dir.path), &list);
		if (listed != DD_OK)
		{
			listing_close(&list);
			return listed;
		}
		pending.p = dd_arena_array(work, 2 + list.entries.len, sizeof *pending.p, _Alignof(folder_pending));
		ok = pending.p != NULL;
		if (ok)
		{
			pending.cap = 2 + list.entries.len;
		}
		if (ok && directories && dir.path.len > h->root_prefix)
		{
			static const folder_name self = {"."};
			static const folder_name parent = {".."};
			if (pattern_matches(&expression, name_text(&self)))
			{
				add_pending(&pending, FOLDER_SELF, &self, dos_string_make(NULL, 0));
			}
			if (pattern_matches(&expression, name_text(&parent)))
			{
				add_pending(&pending, FOLDER_PARENT, &parent, dos_string_make(NULL, 0));
			}
		}
		for (size_t i = 0; ok && i < list.entries.len; ++i)
		{
			const folder_entry* e = &list.entries.p[i];
			if (e->dos.text[0] == 0 || !guest_kind(e->kind) ||
			    (!directories && e->kind == (uint32_t)SYS_KIND_DIRECTORY))
			{
				continue;
			}
			if (!pattern_matches(&expression, name_text(&e->dos)) && !pattern_matches(&expression, e->upper))
			{
				continue;
			}
			add_pending(&pending, FOLDER_ENTRY, &e->dos, e->name);
		}
	}

	// The search owns copies of its folder and its matches, so the listing and the pending matches can be given back.
	folder_search built;
	memset(&built, 0, sizeof built);
	dd_arena_init_growable(&built.arena, h->alloc, DOS_FOLDER_SEARCH_CHUNK);
	bool built_ok = ok;
	if (built_ok)
	{
		built.dir = dd_arena_string(&built.arena, path_text(&dir.path));
		built.parent_length = folder_parent_length(h, path_text(&dir.path));
		built_ok = built.dir.p != NULL;
	}
	if (built_ok && pending.len != 0)
	{
		built.matches.p = dd_arena_array(&built.arena, pending.len, sizeof *built.matches.p, _Alignof(folder_match));
		built_ok = built.matches.p != NULL;
	}
	for (size_t k = 0; built_ok && k < pending.len; ++k)
	{
		const folder_pending* p = &pending.p[k];
		folder_match* m = &built.matches.p[k];
		m->dos = p->dos;
		m->kind = p->kind;
		m->host = dos_string_make(NULL, 0);
		if (p->kind == FOLDER_ENTRY && p->host.len != 0)
		{
			m->host = dd_arena_string(&built.arena, p->host);
			built_ok = m->host.p != NULL;
		}
	}
	listing_close(&list);
	if (!built_ok)
	{
		dd_arena_free(&built.arena);
		return DD_NO_MEMORY;
	}

	built.matches.len = pending.len;
	built.next = 0;
	built.used = true;
	h->searches[slot] = built;
	const dd_status first = find_next(h, slot, info);
	if (first != DD_OK)
	{
		return first;
	}
	*search = slot;
	return DD_OK;
}

static dd_status find_first(dos_folder_host* h, dd_string pattern, uint8_t attributes, uint32_t* search,
                            dos_file_info* info)
{
	dd_arena work;
	dd_arena_init_growable(&work, h->alloc, sizeof(folder_path) + DOS_FOLDER_SEARCH_CHUNK);
	const dd_status status = find_start(h, &work, pattern, attributes, search, info);
	dd_arena_free(&work);
	return status;
}
/* ---- Directories ---------------------------------------------------------------------------------------------- */

static dd_status make_directory(dos_folder_host* h, dd_string path)
{
	folder_where where;
	if (!folder_place(h, path, &where))
	{
		return unplaced(&where, DD_INVALID_ARGUMENT);
	}
	if (where.found)
	{
		return DD_EXISTS;
	}
	return sys_dir_create(path_text(&where.path), NULL);
}

// Never the root of the drive, nor a read-only directory, which Windows keeps.
static dd_status remove_directory(dos_folder_host* h, dd_string path)
{
	folder_path parts;
	if (!dos_parts(path, false, &parts) || parts.len == 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	folder_where where;
	folder_locate(h, path_text(&parts), &where);
	sys_file_info info;
	if (!where.usable)
	{
		return unplaced(&where, DD_NOT_FOUND);
	}
	if (!where.found || !followed_info(path_text(&where.path), &info))
	{
		return DD_NOT_FOUND;
	}
	if (info.kind != SYS_KIND_DIRECTORY)
	{
		return DD_NOT_DIRECTORY;
	}
	if ((info.attributes & SYS_ATTR_READ_ONLY) != 0)
	{
		return DD_ACCESS_DENIED;
	}
	return sys_dir_remove(path_text(&where.path), NULL);
}

static bool directory_exists(dos_folder_host* h, dd_string path)
{
	folder_where where;
	return folder_place(h, path, &where) && where.found && folder_is_directory(path_text(&where.path));
}

/* ---- The table ------------------------------------------------------------------------------------------------ */

static dos_folder_host* as_folder(void* ctx)
{
	return (dos_folder_host*)ctx;
}

static void folder_trace(const dos_folder_host* h, dd_string text)
{
	if (h->verbose && h->logger != NULL)
	{
		h->logger(h->owner, dos_string_make(text.p, text_length(text)));
	}
}

static dd_status t_file_open(void* ctx, dd_string path, dos_open_access access, uint32_t* handle)
{
	return file_open(as_folder(ctx), path, access, handle);
}

static dd_status t_file_create(void* ctx, dd_string path, uint8_t attributes, uint32_t* handle)
{
	return file_create(as_folder(ctx), path, attributes, handle);
}

static void t_file_close(void* ctx, uint32_t handle)
{
	file_close(as_folder(ctx), handle);
}

static dd_status t_file_read(void* ctx, uint32_t handle, dd_slice_u8 buffer, size_t* got)
{
	return file_read(as_folder(ctx), handle, buffer, got);
}

static dd_status t_file_write(void* ctx, uint32_t handle, dd_view_u8 data, size_t* put)
{
	return file_write(as_folder(ctx), handle, data, put);
}

static dd_status t_file_seek(void* ctx, uint32_t handle, int32_t offset, dos_seek_origin origin, uint32_t* position)
{
	return file_seek(as_folder(ctx), handle, offset, origin, position);
}

static dd_status t_file_truncate(void* ctx, uint32_t handle)
{
	return file_truncate(as_folder(ctx), handle);
}

static dd_status t_file_delete(void* ctx, dd_string path)
{
	return file_delete(as_folder(ctx), path);
}

static dd_status t_file_rename(void* ctx, dd_string from, dd_string to)
{
	return file_rename(as_folder(ctx), from, to);
}

static dd_status t_file_copy(void* ctx, dd_string from, dd_string to)
{
	return file_copy(as_folder(ctx), from, to);
}

static dd_status t_file_info(void* ctx, dd_string path, dos_file_info* info)
{
	return file_info(as_folder(ctx), path, info);
}

static dd_status t_file_set_attributes(void* ctx, dd_string path, uint8_t attributes)
{
	return file_set_attributes(as_folder(ctx), path, attributes);
}

static dd_status t_find_first(void* ctx, dd_string pattern, uint8_t attributes, uint32_t* search, dos_file_info* info)
{
	return find_first(as_folder(ctx), pattern, attributes, search, info);
}

static dd_status t_find_next(void* ctx, uint32_t search, dos_file_info* info)
{
	return find_next(as_folder(ctx), search, info);
}

static void t_find_close(void* ctx, uint32_t search)
{
	dos_folder_host* h = as_folder(ctx);
	if (search < DOS_FOLDER_MAX_SEARCHES)
	{
		search_close(&h->searches[search]);
	}
}

static dd_status t_make_directory(void* ctx, dd_string path)
{
	return make_directory(as_folder(ctx), path);
}

static dd_status t_remove_directory(void* ctx, dd_string path)
{
	return remove_directory(as_folder(ctx), path);
}

static bool t_directory_exists(void* ctx, dd_string path)
{
	return directory_exists(as_folder(ctx), path);
}

// The bytes the caller may use on the root folder's drive, at most 0x7fffffff; 32 MB if the system cannot say.
static uint32_t folder_free_space(const dos_folder_host* h)
{
	uint64_t available = 0;
	uint64_t total = 0;
	if (sys_volume_space(path_text(&h->root), &available, &total, NULL) != DD_OK)
	{
		return DOS_FOLDER_FREE_SPACE;
	}
	return available > DOS_FOLDER_MAX_FREE_SPACE ? (uint32_t)DOS_FOLDER_MAX_FREE_SPACE : (uint32_t)available;
}

static uint32_t t_free_space(void* ctx)
{
	return folder_free_space(as_folder(ctx));
}

static void t_clock(void* ctx, dos_wall_time* now)
{
	dos_folder_host_clock(as_folder(ctx), now);
}

static void t_trace(void* ctx, dd_string text)
{
	folder_trace(as_folder(ctx), text);
}

/* ---- Public API ----------------------------------------------------------------------------------------------- */

size_t dos_folder_host_size(void)
{
	return sizeof(dos_folder_host) + _Alignof(dos_folder_host) - 1;
}

dd_status dos_folder_host_init(dd_slice_u8 block, const dos_folder_host_config* config, dos_folder_host** out,
                               dd_error* error)
{
	DOS_CHECK(config != NULL && config->alloc != NULL && out != NULL);
	const size_t align = _Alignof(dos_folder_host);
	if (block.p == NULL)
	{
		return DD_TOO_SMALL;
	}
	const size_t pad = (size_t)((align - ((uintptr_t)block.p & (align - 1))) & (align - 1));
	if (pad > block.len || block.len - pad < sizeof(dos_folder_host))
	{
		return DD_TOO_SMALL;
	}
	folder_path current;
	const dd_status status = current_folder(&current, error);
	if (status != DD_OK)
	{
		return status;
	}

	dos_folder_host* h = (dos_folder_host*)(void*)(block.p + pad);
	memset(h, 0, sizeof *h);
	h->alloc = config->alloc;
	h->block_size = block.len;
	h->windows = current.len == 0 || current.text[0] != '/';
	if (!normal_path(path_text(&current), h->windows, &h->root))
	{
		return dd_fail(error, DD_TOO_LARGE, (dd_string)DD_STR("the current folder's path is too long"));
	}
	h->root_prefix = prefix_length(path_text(&h->root), h->windows);
	*out = h;
	return DD_OK;
}

dd_status dos_folder_host_create(const dos_folder_host_config* config, const dd_allocator* alloc, dos_folder_host** out,
                                 dd_error* error)
{
	DOS_CHECK(alloc != NULL && out != NULL);
	_Static_assert(_Alignof(dos_folder_host) <= 8, "a folder host is aligned as an allocator's block is");
	const size_t size = dos_folder_host_size();
	uint8_t* block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	dos_folder_host* h = NULL;
	const dd_status status = dos_folder_host_init(dos_slice_u8_make(block, size), config, &h, error);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
		return status;
	}
	DOS_CHECK((uint8_t*)h == block);
	*out = h;
	return DD_OK;
}

void dos_folder_host_close(dos_folder_host* h)
{
	for (uint32_t i = 0; i < DOS_FOLDER_MAX_FILES; ++i)
	{
		file_close(h, i);
	}
	for (size_t i = 0; i < DOS_FOLDER_MAX_SEARCHES; ++i)
	{
		search_close(&h->searches[i]);
	}
}

void dos_folder_host_destroy(dos_folder_host* h, const dd_allocator* alloc)
{
	if (h == NULL)
	{
		return;
	}
	dos_folder_host_close(h);
	dd_free(alloc, h, h->block_size);
}

dos_host dos_folder_host_table(dos_folder_host* h)
{
	DOS_CHECK(h != NULL);
	const dos_host table = {
		.ctx = h,
		.file_open = t_file_open,
		.file_create = t_file_create,
		.file_close = t_file_close,
		.file_read = t_file_read,
		.file_write = t_file_write,
		.file_seek = t_file_seek,
		.file_truncate = t_file_truncate,
		.file_delete = t_file_delete,
		.file_rename = t_file_rename,
		.file_copy = t_file_copy,
		.file_info = t_file_info,
		.file_set_attributes = t_file_set_attributes,
		.find_first = t_find_first,
		.find_next = t_find_next,
		.find_close = t_find_close,
		.make_directory = t_make_directory,
		.remove_directory = t_remove_directory,
		.directory_exists = t_directory_exists,
		.free_space = t_free_space,
		.clock = t_clock,
		.trace = t_trace,
	};
	return table;
}

// The folder a DOS string names, made absolute: under the current folder when it is relative.
static dd_status absolute_folder(const dos_folder_host* h, dd_string directory, folder_path* out)
{
	const dd_string text = dos_string_sub(directory, 0, text_length(directory));
	if (prefix_length(text, h->windows) != 0)
	{
		return path_from(text, out) ? DD_OK : DD_TOO_LARGE;
	}
	const dd_status status = current_folder(out, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	return append_part(h, out, text) ? DD_OK : DD_TOO_LARGE;
}

dd_status dos_folder_host_set_root(dos_folder_host* h, dd_string directory)
{
	folder_path joined;
	const dd_status status = absolute_folder(h, directory, &joined);
	if (status != DD_OK)
	{
		return status;
	}
	folder_path normal;
	if (!normal_path(path_text(&joined), h->windows, &normal))
	{
		return DD_TOO_LARGE;
	}
	sys_file_info info;
	if (!followed_info(path_text(&normal), &info))
	{
		return DD_NOT_FOUND;
	}
	if (info.kind != SYS_KIND_DIRECTORY)
	{
		return DD_NOT_DIRECTORY;
	}
	h->root = normal;
	h->root_prefix = prefix_length(path_text(&h->root), h->windows);
	return DD_OK;
}

dd_string dos_folder_host_root(const dos_folder_host* h)
{
	return path_text(&h->root);
}

dd_status dos_folder_host_to_host_path(const dos_folder_host* h, dd_string dos_path, dd_slice_u8 out, size_t* length)
{
	folder_where where;
	if (!folder_place(h, dos_path, &where))
	{
		return unplaced(&where, DD_INVALID_ARGUMENT);
	}
	if (out.len < where.path.len + 1)
	{
		*length = where.path.len + 1;
		return DD_TOO_SMALL;
	}
	memcpy(out.p, where.path.text, where.path.len + 1);
	*length = where.path.len;
	return DD_OK;
}

void dos_folder_host_set_verbose(dos_folder_host* h, bool verbose)
{
	h->verbose = verbose;
}

void dos_folder_host_set_owner(dos_folder_host* h, void* owner)
{
	h->owner = owner;
}

void* dos_folder_host_owner(const dos_folder_host* h)
{
	return h->owner;
}

void dos_folder_host_set_log(dos_folder_host* h, dos_folder_log_fn* log)
{
	h->logger = log;
}

void dos_folder_host_clock(dos_folder_host* h, dos_wall_time* now)
{
	(void)h;
	const int64_t utc = sys_utc_now();
	int64_t local = utc;
	if (sys_utc_to_local(utc, &local) != DD_OK)
	{
		local = utc;
	}
	wall_from_local(local, now);
}
