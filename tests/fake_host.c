/* libdos by Zac Walker
 *
 * See fake_host.h. Fixed tables, as small as the tests need, and each file's bytes from the tally. */

#include "fake_host.h"

#include <string.h>

enum
{
	FAKE_FILES = 64,
	FAKE_DIRECTORIES = 16,
	FAKE_HANDLES = 32,
	FAKE_SEARCHES = 32,
	FAKE_NATIVES = 8,
	FAKE_PATH = 96,
	FAKE_NAME = 16,
	FAKE_CONSOLE = 4096,
	FAKE_VIDEO = 512,
	FAKE_TAIL = 160
};

/* A path or a name the fake keeps, in storage of its own. */
typedef struct fake_text
{
	size_t len;
	char text[FAKE_PATH];
} fake_text;

typedef struct fake_file
{
	bool used;
	fake_text path;
	uint8_t* data; /* cap bytes from the tally, len of them the file's */
	size_t len;
	size_t cap;
} fake_file;

typedef struct fake_directory
{
	bool used;
	fake_text path;
} fake_directory;

typedef struct fake_handle
{
	bool used;
	uint32_t file;
	size_t position;
} fake_handle;

/* A search: the files it matched when it started, in the order of their paths, and the next to give. */
typedef struct fake_search
{
	bool used;
	uint32_t count;
	uint32_t next;
	uint32_t files[FAKE_FILES];
} fake_search;

typedef struct fake_native
{
	bool used;
	fake_text name; /* shorter than FAKE_NAME */
	uint8_t exit_code;
} fake_native;

struct dos_fake_host
{
	const dd_allocator* alloc;
	fake_file files[FAKE_FILES];
	fake_directory directories[FAKE_DIRECTORIES];
	fake_handle handles[FAKE_HANDLES];
	fake_search searches[FAKE_SEARCHES];
	fake_native natives[FAKE_NATIVES];
	bool takes_console;
	bool terminal;
	size_t console_len;
	uint8_t console[FAKE_CONSOLE];
	size_t video_len;
	uint8_t video[FAKE_VIDEO];
	size_t tail_len;
	uint8_t tail[FAKE_TAIL];
};

static dos_fake_host* fake_of(void* ctx)
{
	return (dos_fake_host*)ctx;
}

static dd_string text_view(const fake_text* text)
{
	return dd_string_make((const uint8_t*)text->text, text->len);
}

/* Keeps text in out: false, and out untouched, when it does not fit. */
static bool text_set(fake_text* out, dd_string text)
{
	if (text.len >= sizeof out->text)
	{
		return false;
	}
	if (text.len != 0)
	{
		memcpy(out->text, text.p, text.len);
	}
	out->text[text.len] = '\0';
	out->len = text.len;
	return true;
}

static bool file_index(const dos_fake_host* h, dd_string path, uint32_t* index)
{
	for (uint32_t i = 0; i < FAKE_FILES; ++i)
	{
		const fake_file* f = &h->files[i];
		if (f->used && dd_string_eq(text_view(&f->path), path))
		{
			*index = i;
			return true;
		}
	}
	return false;
}

static bool directory_index(const dos_fake_host* h, dd_string path, uint32_t* index)
{
	for (uint32_t i = 0; i < FAKE_DIRECTORIES; ++i)
	{
		const fake_directory* d = &h->directories[i];
		if (d->used && dd_string_eq(text_view(&d->path), path))
		{
			*index = i;
			return true;
		}
	}
	return false;
}

/* Room for need bytes in f, its bytes kept. */
static bool reserve(dos_fake_host* h, fake_file* f, size_t need)
{
	if (need <= f->cap)
	{
		return true;
	}
	size_t cap = f->cap < 64 ? 64 : f->cap;
	while (cap < need)
	{
		if (!dd_mul_size(cap, 2, &cap))
		{
			cap = need;
		}
	}
	uint8_t* p = (uint8_t*)dd_alloc(h->alloc, cap);
	if (p == NULL)
	{
		return false;
	}
	if (f->len != 0)
	{
		memcpy(p, f->data, f->len);
	}
	dd_free(h->alloc, f->data, f->cap);
	f->data = p;
	f->cap = cap;
	return true;
}

static void release_file(dos_fake_host* h, fake_file* f)
{
	dd_free(h->alloc, f->data, f->cap);
	memset(f, 0, sizeof *f);
}

/* The file at path, emptied, or a new empty one. */
static bool make_file(dos_fake_host* h, dd_string path, uint32_t* index)
{
	if (file_index(h, path, index))
	{
		h->files[*index].len = 0;
		return true;
	}
	for (uint32_t i = 0; i < FAKE_FILES; ++i)
	{
		fake_file* f = &h->files[i];
		if (!f->used)
		{
			if (!text_set(&f->path, path))
			{
				return false;
			}
			f->used = true;
			f->len = 0;
			*index = i;
			return true;
		}
	}
	return false;
}

static bool open_handle(dos_fake_host* h, uint32_t file, uint32_t* handle)
{
	for (uint32_t i = 0; i < FAKE_HANDLES; ++i)
	{
		fake_handle* k = &h->handles[i];
		if (!k->used)
		{
			k->used = true;
			k->file = file;
			k->position = 0;
			*handle = i;
			return true;
		}
	}
	return false;
}

/* The handle's state and its file, or null for a handle that is not open on a file that is there. */
static fake_handle* open_file(dos_fake_host* h, uint32_t handle, fake_file** file)
{
	if (handle >= FAKE_HANDLES || !h->handles[handle].used)
	{
		return NULL;
	}
	fake_handle* k = &h->handles[handle];
	if (!h->files[k->file].used)
	{
		return NULL;
	}
	*file = &h->files[k->file];
	return k;
}

/* What DOS sees of a file or a directory: the name after the path's last backslash. */
static void describe(dd_string path, bool file, size_t size, dos_file_info* info)
{
	size_t start = 0;
	memset(info, 0, sizeof *info);
	for (size_t i = 0; i < path.len; ++i)
	{
		if (path.p[i] == '\\')
		{
			start = i + 1;
		}
	}
	size_t n = path.len - start;
	if (n > sizeof info->name - 1)
	{
		n = sizeof info->name - 1;
	}
	if (n != 0)
	{
		memcpy(info->name, path.p + start, n);
	}
	info->name[n] = '\0';
	info->size = (uint32_t)size;
	info->directory = !file;
	info->attributes = (uint8_t)(file ? 0x20 : 0x10);
}

static void describe_file(const fake_file* f, dos_file_info* info)
{
	describe(text_view(&f->path), true, f->len, info);
}

/* DOS's wildcards as the tests need them: "*.*" is every name, and otherwise * is any run and ? any one character. */
static bool matches(dd_string mask, dd_string name)
{
	size_t m = 0;
	size_t n = 0;
	size_t star = 0;
	size_t resume = 0;
	bool starred = false;
	if (mask.len == 3 && memcmp(mask.p, "*.*", 3) == 0)
	{
		return true;
	}
	while (n < name.len)
	{
		if (m < mask.len && (mask.p[m] == '?' || mask.p[m] == name.p[n]))
		{
			++m;
			++n;
		}
		else if (m < mask.len && mask.p[m] == '*')
		{
			starred = true;
			star = m;
			++m;
			resume = n;
		}
		else if (starred)
		{
			m = star + 1;
			++resume;
			n = resume;
		}
		else
		{
			return false;
		}
	}
	while (m < mask.len && mask.p[m] == '*')
	{
		++m;
	}
	return m == mask.len;
}

static bool path_before(const fake_file* a, const fake_file* b)
{
	const dd_string x = text_view(&a->path);
	const dd_string y = text_view(&b->path);
	const size_t n = x.len < y.len ? x.len : y.len;
	const int order = n != 0 ? memcmp(x.p, y.p, n) : 0;
	return order < 0 || (order == 0 && x.len < y.len);
}

/* ---- The table -------------------------------------------------------------------------------------------- */

static dd_status fake_file_open(void* ctx, dd_string path, dos_open_access access, uint32_t* handle)
{
	dos_fake_host* h = fake_of(ctx);
	uint32_t file = 0;
	(void)access;
	if (!file_index(h, path, &file))
	{
		return DD_NOT_FOUND;
	}
	return open_handle(h, file, handle) ? DD_OK : DD_LIMIT;
}

static dd_status fake_file_create(void* ctx, dd_string path, uint8_t attributes, uint32_t* handle)
{
	dos_fake_host* h = fake_of(ctx);
	uint32_t file = 0;
	(void)attributes;
	if (!make_file(h, path, &file))
	{
		return DD_LIMIT;
	}
	return open_handle(h, file, handle) ? DD_OK : DD_LIMIT;
}

static void fake_file_close(void* ctx, uint32_t handle)
{
	dos_fake_host* h = fake_of(ctx);
	if (handle < FAKE_HANDLES)
	{
		h->handles[handle].used = false;
	}
}

static dd_status fake_file_read(void* ctx, uint32_t handle, dd_slice_u8 buffer, size_t* got)
{
	dos_fake_host* h = fake_of(ctx);
	fake_file* f = NULL;
	fake_handle* k = open_file(h, handle, &f);
	if (k == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	size_t n = 0;
	if (k->position < f->len)
	{
		n = f->len - k->position < buffer.len ? f->len - k->position : buffer.len;
	}
	if (n != 0)
	{
		memcpy(buffer.p, f->data + k->position, n);
	}
	k->position += n;
	*got = n;
	return DD_OK;
}

static dd_status fake_file_write(void* ctx, uint32_t handle, dd_view_u8 data, size_t* put)
{
	dos_fake_host* h = fake_of(ctx);
	fake_file* f = NULL;
	fake_handle* k = open_file(h, handle, &f);
	size_t end = 0;
	if (k == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!dd_add_size(k->position, data.len, &end))
	{
		return DD_TOO_LARGE;
	}
	if (!reserve(h, f, end))
	{
		return DD_NO_MEMORY;
	}
	if (k->position > f->len)
	{
		memset(f->data + f->len, 0, k->position - f->len);
	}
	if (data.len != 0)
	{
		memcpy(f->data + k->position, data.p, data.len);
	}
	if (end > f->len)
	{
		f->len = end;
	}
	k->position = end;
	*put = data.len;
	return DD_OK;
}

static dd_status fake_file_seek(void* ctx, uint32_t handle, int32_t offset, dos_seek_origin origin, uint32_t* position)
{
	dos_fake_host* h = fake_of(ctx);
	fake_file* f = NULL;
	fake_handle* k = open_file(h, handle, &f);
	int64_t base = 0;
	if (k == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	switch (origin)
	{
	case DOS_SEEK_START: base = 0; break;
	case DOS_SEEK_CURRENT: base = (int64_t)k->position; break;
	case DOS_SEEK_END: base = (int64_t)f->len; break;
	}
	const int64_t at = base + offset;
	if (at < 0)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (at > INT32_MAX)
	{
		return DD_TOO_LARGE;
	}
	k->position = (size_t)at;
	*position = (uint32_t)at;
	return DD_OK;
}

static dd_status fake_file_truncate(void* ctx, uint32_t handle)
{
	dos_fake_host* h = fake_of(ctx);
	fake_file* f = NULL;
	fake_handle* k = open_file(h, handle, &f);
	if (k == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (!reserve(h, f, k->position))
	{
		return DD_NO_MEMORY;
	}
	if (k->position > f->len)
	{
		memset(f->data + f->len, 0, k->position - f->len);
	}
	f->len = k->position;
	return DD_OK;
}

static dd_status fake_file_delete(void* ctx, dd_string path)
{
	dos_fake_host* h = fake_of(ctx);
	uint32_t file = 0;
	if (!file_index(h, path, &file))
	{
		return DD_NOT_FOUND;
	}
	release_file(h, &h->files[file]);
	return DD_OK;
}

static dd_status fake_file_rename(void* ctx, dd_string from, dd_string to)
{
	dos_fake_host* h = fake_of(ctx);
	uint32_t file = 0;
	uint32_t taken = 0;
	if (!file_index(h, from, &file))
	{
		return DD_NOT_FOUND;
	}
	if (file_index(h, to, &taken))
	{
		return DD_EXISTS;
	}
	fake_file* f = &h->files[file];
	return text_set(&f->path, to) ? DD_OK : DD_TOO_LARGE;
}

static dd_status fake_file_info(void* ctx, dd_string path, dos_file_info* info)
{
	const dos_fake_host* h = fake_of(ctx);
	uint32_t index = 0;
	if (file_index(h, path, &index))
	{
		describe_file(&h->files[index], info);
		return DD_OK;
	}
	if (directory_index(h, path, &index))
	{
		const fake_directory* d = &h->directories[index];
		describe(text_view(&d->path), false, 0, info);
		return DD_OK;
	}
	return DD_NOT_FOUND;
}

static dd_status fake_file_set_attributes(void* ctx, dd_string path, uint8_t attributes)
{
	const dos_fake_host* h = fake_of(ctx);
	uint32_t file = 0;
	(void)attributes;
	return file_index(h, path, &file) ? DD_OK : DD_NOT_FOUND;
}

/* Gives the search's next file that is still there, into *info: false when it has none left. */
static bool search_step(dos_fake_host* h, fake_search* s, dos_file_info* info)
{
	while (s->next < s->count)
	{
		const fake_file* f = &h->files[s->files[s->next]];
		++s->next;
		if (f->used)
		{
			describe_file(f, info);
			return true;
		}
	}
	return false;
}

static dd_status fake_find_first(void* ctx, dd_string pattern, uint8_t attributes, uint32_t* search,
                                 dos_file_info* info)
{
	dos_fake_host* h = fake_of(ctx);
	size_t cut = 0;
	(void)attributes;
	if (pattern.len == 0)
	{
		return DD_NOT_FOUND;
	}
	for (size_t i = 0; i < pattern.len; ++i)
	{
		if (pattern.p[i] == '\\')
		{
			cut = i + 1;
		}
	}
	const dd_string directory = dd_string_make(pattern.p, cut);
	const dd_string mask = dd_string_make(pattern.p + cut, pattern.len - cut);
	for (uint32_t i = 0; i < FAKE_SEARCHES; ++i)
	{
		fake_search* s = &h->searches[i];
		if (s->used)
		{
			continue;
		}
		s->count = 0;
		s->next = 0;
		for (uint32_t j = 0; j < FAKE_FILES; ++j)
		{
			const fake_file* f = &h->files[j];
			const dd_string file_path = text_view(&f->path);
			if (!f->used || file_path.len <= directory.len ||
			    (directory.len != 0 && memcmp(file_path.p, directory.p, directory.len) != 0))
			{
				continue;
			}
			const dd_string name = dd_string_make(file_path.p + directory.len, file_path.len - directory.len);
			if (memchr(name.p, '\\', name.len) != NULL || !matches(mask, name))
			{
				continue;
			}
			/* Kept in the order of the paths, as a sorted map would give them. */
			uint32_t at = s->count;
			while (at > 0 && path_before(f, &h->files[s->files[at - 1]]))
			{
				s->files[at] = s->files[at - 1];
				--at;
			}
			s->files[at] = j;
			++s->count;
		}
		if (!search_step(h, s, info))
		{
			return DD_NOT_FOUND;
		}
		s->used = true;
		*search = i;
		return DD_OK;
	}
	return DD_LIMIT;
}

static dd_status fake_find_next(void* ctx, uint32_t search, dos_file_info* info)
{
	dos_fake_host* h = fake_of(ctx);
	if (search >= FAKE_SEARCHES || !h->searches[search].used)
	{
		return DD_NOT_FOUND;
	}
	fake_search* s = &h->searches[search];
	if (!search_step(h, s, info))
	{
		s->used = false;
		return DD_NOT_FOUND;
	}
	return DD_OK;
}

static void fake_find_close(void* ctx, uint32_t search)
{
	dos_fake_host* h = fake_of(ctx);
	if (search < FAKE_SEARCHES)
	{
		h->searches[search].used = false;
	}
}

static dd_status fake_make_directory(void* ctx, dd_string path)
{
	dos_fake_host* h = fake_of(ctx);
	uint32_t index = 0;
	if (directory_index(h, path, &index))
	{
		return DD_EXISTS;
	}
	for (uint32_t i = 0; i < FAKE_DIRECTORIES; ++i)
	{
		fake_directory* d = &h->directories[i];
		if (!d->used)
		{
			if (!text_set(&d->path, path))
			{
				return DD_TOO_LARGE;
			}
			d->used = true;
			return DD_OK;
		}
	}
	return DD_LIMIT;
}

static dd_status fake_remove_directory(void* ctx, dd_string path)
{
	dos_fake_host* h = fake_of(ctx);
	uint32_t index = 0;
	if (!directory_index(h, path, &index))
	{
		return DD_NOT_FOUND;
	}
	memset(&h->directories[index], 0, sizeof h->directories[index]);
	return DD_OK;
}

static bool fake_directory_exists(void* ctx, dd_string path)
{
	uint32_t index = 0;
	return directory_index(fake_of(ctx), path, &index);
}

static uint32_t fake_free_space(void* ctx)
{
	(void)ctx;
	return 0x100000;
}

static void fake_clock(void* ctx, dos_wall_time* now)
{
	(void)ctx;
	memset(now, 0, sizeof *now);
	now->year = 1988;
	now->month = 6;
	now->day = 15;
	now->weekday = 3;
	now->hour = 12;
}

/* Appends what fits of data to a capture, *len bytes of storage so far. */
static void capture(dd_slice_u8 storage, size_t* len, dd_view_u8 data)
{
	const size_t n = data.len < storage.len - *len ? data.len : storage.len - *len;
	if (n != 0)
	{
		memcpy(storage.p + *len, data.p, n);
	}
	*len += n;
}

static bool fake_console_write(void* ctx, uint16_t handle, dd_view_u8 data)
{
	dos_fake_host* h = fake_of(ctx);
	(void)handle;
	if (!h->takes_console)
	{
		return false;
	}
	capture(dd_slice_u8_make(h->console, sizeof h->console), &h->console_len, data);
	return true;
}

static dd_status fake_console_read(void* ctx, dd_slice_u8 data, size_t* got)
{
	const dos_fake_host* h = fake_of(ctx);
	(void)data;
	if (!h->takes_console)
	{
		return DD_UNSUPPORTED;
	}
	*got = 0;
	return DD_OK;
}

static bool fake_console_is_device(void* ctx, uint16_t handle)
{
	(void)handle;
	return fake_of(ctx)->terminal;
}

static dd_status fake_run_native(void* ctx, dd_string name, dd_string tail, dd_string directory, uint8_t* exit_code)
{
	dos_fake_host* h = fake_of(ctx);
	(void)directory;
	for (uint32_t i = 0; i < FAKE_NATIVES; ++i)
	{
		const fake_native* n = &h->natives[i];
		if (n->used && dd_string_eq(text_view(&n->name), name))
		{
			h->tail_len = 0;
			capture(dd_slice_u8_make(h->tail, sizeof h->tail), &h->tail_len, dd_string_bytes(tail));
			*exit_code = n->exit_code;
			return DD_OK;
		}
	}
	return DD_NOT_FOUND;
}

static void fake_video_text(void* ctx, uint8_t character)
{
	dos_fake_host* h = fake_of(ctx);
	capture(dd_slice_u8_make(h->video, sizeof h->video), &h->video_len, dd_view_u8_make(&character, 1));
}

/* ---- The fake --------------------------------------------------------------------------------------------- */

dos_fake_host* dos_fake_host_create(dd_test* t)
{
	dos_fake_host* h = (dos_fake_host*)dd_alloc(t->alloc, sizeof *h);
	if (!DD_EXPECT(t, h != NULL))
	{
		return NULL;
	}
	memset(h, 0, sizeof *h);
	h->alloc = t->alloc;
	h->terminal = true;
	(void)dos_fake_host_add_directory(h, "C:\\"); /* the first slot of an empty table is always free */
	return h;
}

void dos_fake_host_destroy(dos_fake_host* h)
{
	if (h == NULL)
	{
		return;
	}
	for (uint32_t i = 0; i < FAKE_FILES; ++i)
	{
		release_file(h, &h->files[i]);
	}
	dd_free(h->alloc, h, sizeof *h);
}

dos_host dos_fake_host_table(dos_fake_host* h)
{
	dos_host table;
	memset(&table, 0, sizeof table);
	table.ctx = h;
	table.file_open = fake_file_open;
	table.file_create = fake_file_create;
	table.file_close = fake_file_close;
	table.file_read = fake_file_read;
	table.file_write = fake_file_write;
	table.file_seek = fake_file_seek;
	table.file_truncate = fake_file_truncate;
	table.file_delete = fake_file_delete;
	table.file_rename = fake_file_rename;
	table.file_info = fake_file_info;
	table.file_set_attributes = fake_file_set_attributes;
	table.find_first = fake_find_first;
	table.find_next = fake_find_next;
	table.find_close = fake_find_close;
	table.make_directory = fake_make_directory;
	table.remove_directory = fake_remove_directory;
	table.directory_exists = fake_directory_exists;
	table.free_space = fake_free_space;
	table.clock = fake_clock;
	table.console_write = fake_console_write;
	table.console_read = fake_console_read;
	table.console_is_device = fake_console_is_device;
	table.run_native = fake_run_native;
	table.video_text = fake_video_text;
	return table;
}

bool dos_fake_host_add_file(dos_fake_host* h, const char* path, dd_view_u8 contents)
{
	uint32_t index = 0;
	if (!make_file(h, dd_string_cstr(path), &index))
	{
		return false;
	}
	fake_file* f = &h->files[index];
	if (!reserve(h, f, contents.len))
	{
		return false;
	}
	if (contents.len != 0)
	{
		memcpy(f->data, contents.p, contents.len);
	}
	f->len = contents.len;
	return true;
}

bool dos_fake_host_add_text(dos_fake_host* h, const char* path, const char* text)
{
	return dos_fake_host_add_file(h, path, dd_string_bytes(dd_string_cstr(text)));
}

bool dos_fake_host_add_directory(dos_fake_host* h, const char* path)
{
	return fake_make_directory(h, dd_string_cstr(path)) == DD_OK;
}

bool dos_fake_host_add_native(dos_fake_host* h, const char* name, uint8_t exit_code)
{
	const dd_string text = dd_string_cstr(name);
	if (text.len >= FAKE_NAME)
	{
		return false;
	}
	for (uint32_t i = 0; i < FAKE_NATIVES; ++i)
	{
		fake_native* n = &h->natives[i];
		if (!n->used)
		{
			if (!text_set(&n->name, text))
			{
				return false;
			}
			n->exit_code = exit_code;
			n->used = true;
			return true;
		}
	}
	return false;
}

void dos_fake_host_take_console(dos_fake_host* h, bool take)
{
	h->takes_console = take;
}

void dos_fake_host_set_terminal(dos_fake_host* h, bool terminal)
{
	h->terminal = terminal;
}

bool dos_fake_host_has_file(const dos_fake_host* h, const char* path)
{
	uint32_t index = 0;
	return file_index(h, dd_string_cstr(path), &index);
}

bool dos_fake_host_has_directory(const dos_fake_host* h, const char* path)
{
	uint32_t index = 0;
	return directory_index(h, dd_string_cstr(path), &index);
}

dd_view_u8 dos_fake_host_file(const dos_fake_host* h, const char* path)
{
	uint32_t index = 0;
	if (!file_index(h, dd_string_cstr(path), &index))
	{
		return dd_view_u8_make(NULL, 0);
	}
	return dd_view_u8_make(h->files[index].data, h->files[index].len);
}

bool dos_fake_host_file_is(const dos_fake_host* h, const char* path, const char* text)
{
	uint32_t index = 0;
	if (!file_index(h, dd_string_cstr(path), &index))
	{
		return false;
	}
	const fake_file* f = &h->files[index];
	const size_t len = strlen(text);
	return f->len == len && (len == 0 || memcmp(f->data, text, len) == 0);
}

dd_string dos_fake_host_console(const dos_fake_host* h)
{
	return dd_string_make(h->console, h->console_len);
}

dd_string dos_fake_host_video(const dos_fake_host* h)
{
	return dd_string_make(h->video, h->video_len);
}

dd_string dos_fake_host_native_tail(const dos_fake_host* h)
{
	return dd_string_make(h->tail, h->tail_len);
}

uint32_t dos_fake_host_open_searches(const dos_fake_host* h)
{
	uint32_t count = 0;
	for (uint32_t i = 0; i < FAKE_SEARCHES; ++i)
	{
		count += h->searches[i].used ? 1u : 0u;
	}
	return count;
}

uint32_t dos_fake_host_open_files(const dos_fake_host* h)
{
	uint32_t count = 0;
	for (uint32_t i = 0; i < FAKE_HANDLES; ++i)
	{
		count += h->handles[i].used ? 1u : 0u;
	}
	return count;
}
