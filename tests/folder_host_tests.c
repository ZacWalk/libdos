/* libdos by Zac Walker
 *
 * The folder host against real folders: the instance and its allocations; the root; DOS's view of the host's files -
 * names in upper case and 8.3, an alias for a long one, found whatever their case; wildcards as DOS matches them; the
 * attributes; files read, written and cut short, open twice, deleted and renamed while open; copies that keep their
 * date; the local clock; directories, the free space and the searches open at once; the verbose log; upward traversal;
 * and a program ddc built doing all of it from DOS. */

#include "libdos/folder-host.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/path.h"

#include "folder_suites.h"
#include "scratch.h"
#include "support.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ---- A drive in a scratch folder ---------------------------------------------------------------------------- */

typedef struct folder_drive
{
	dos_scratch scratch;
	dos_folder_host* host;
	dos_host table;
} folder_drive;

static void drive_free(dd_test* t, folder_drive* d)
{
	dos_folder_host_destroy(d->host, t->alloc);
	d->host = NULL;
	dos_scratch_remove(&d->scratch);
}

/* The scratch folder's drive/ filled as the tests expect it, outside.txt beside it, and a host whose drive it is:
   false, with the test failed, when it cannot be made. The caller frees it, made or not. */
static bool drive_make(dd_test* t, folder_drive* d)
{
	memset(d, 0, sizeof *d);
	if (!dos_scratch_make(t, &d->scratch))
	{
		return false;
	}
	static const char* const folders[] = {"drive", "drive/SUBDIR", "drive/lower", "drive/Long Directory"};
	for (size_t i = 0; i < sizeof folders / sizeof folders[0]; ++i)
	{
		if (!dos_scratch_make_folder(t, &d->scratch, folders[i]))
		{
			return false;
		}
	}
	/* In this order: Windows numbers the aliases of a name as they are made. */
	// clang-format off
	static const char* const files[][2] = {
		{"drive/GAME.EXE", "MZ"},          {"drive/readme.txt", "read me"},           {"drive/Mixed.Dat", "mixed"},
		{"drive/NOEXT", "x"},              {"drive/FILE1.TXT", "1"},                  {"drive/FILE.TXT", ""},
		{"drive/a.b", "ab"},               {"drive/longfilename.text", "first"},      {"drive/longfilename2.text", "second!"},
		{"drive/my file.txt", "spaced"},   {"drive/SUBDIR/INNER.TXT", "inner"},       {"drive/lower/deep.txt", "deep"},
		{"drive/Long Directory/x.txt", "x"}, {"outside.txt", "outside"},
	};
	// clang-format on
	for (size_t i = 0; i < sizeof files / sizeof files[0]; ++i)
	{
		if (!dos_scratch_write(t, &d->scratch, files[i][0], files[i][1]))
		{
			return false;
		}
	}
	const dos_folder_host_config config = {t->alloc};
	if (!DD_EXPECT_OK(t, dos_folder_host_create(&config, t->alloc, &d->host, NULL)))
	{
		return false;
	}
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	const dd_string root = dos_scratch_path(&d->scratch, "drive", dd_slice_u8_make(storage, sizeof storage));
	if (!DD_EXPECT_OK(t, dos_folder_host_set_root(d->host, root)))
	{
		return false;
	}
	d->table = dos_folder_host_table(d->host);
	return true;
}

/* ---- The table, called as a program would ------------------------------------------------------------------ */

static dd_status info_of(const folder_drive* d, const char* path, dos_file_info* info)
{
	return d->table.file_info(d->table.ctx, dos_test_str(path), info);
}

static bool has(const folder_drive* d, const char* path)
{
	dos_file_info info;
	return info_of(d, path, &info) == DD_OK;
}

static dd_status open_file(const folder_drive* d, const char* path, dos_open_access access, uint32_t* handle)
{
	return d->table.file_open(d->table.ctx, dos_test_str(path), access, handle);
}

static dd_status create_file(const folder_drive* d, const char* path, uint8_t attributes, uint32_t* handle)
{
	return d->table.file_create(d->table.ctx, dos_test_str(path), attributes, handle);
}

static void close_file(const folder_drive* d, uint32_t handle)
{
	d->table.file_close(d->table.ctx, handle);
}

/* The bytes read into out, or SIZE_MAX when the read fails. */
static size_t read_from(const folder_drive* d, uint32_t handle, dd_slice_u8 out)
{
	size_t got = 0;
	return d->table.file_read(d->table.ctx, handle, out, &got) == DD_OK ? got : SIZE_MAX;
}

static size_t write_to(const folder_drive* d, uint32_t handle, const char* text)
{
	size_t put = 0;
	return d->table.file_write(d->table.ctx, handle, dd_string_bytes(dos_test_str(text)), &put) == DD_OK ? put
	                                                                                                     : SIZE_MAX;
}

/* The new position, or UINT32_MAX when the seek fails. */
static uint32_t seek_to(const folder_drive* d, uint32_t handle, int32_t offset, dos_seek_origin origin)
{
	uint32_t position = 0;
	return d->table.file_seek(d->table.ctx, handle, offset, origin, &position) == DD_OK ? position : UINT32_MAX;
}

static dd_status set_attributes(const folder_drive* d, const char* path, uint8_t attributes)
{
	return d->table.file_set_attributes(d->table.ctx, dos_test_str(path), attributes);
}

static dd_status rename_file(const folder_drive* d, const char* from, const char* to)
{
	return d->table.file_rename(d->table.ctx, dos_test_str(from), dos_test_str(to));
}

static dd_status copy_file(const folder_drive* d, const char* from, const char* to)
{
	return d->table.file_copy(d->table.ctx, dos_test_str(from), dos_test_str(to));
}

static bool directory_exists(const folder_drive* d, const char* path)
{
	return d->table.directory_exists(d->table.ctx, dos_test_str(path));
}

/* The names a search finds, in the order the host gives them, separated by spaces: valid until the next call. */
static dd_string names(const folder_drive* d, const char* pattern, uint8_t attributes)
{
	static char text[2048];
	size_t at = 0;
	text[0] = '\0';
	dos_file_info info;
	uint32_t search = 0;
	if (d->table.find_first(d->table.ctx, dos_test_str(pattern), attributes, &search, &info) == DD_OK)
	{
		do
		{
			const int n = snprintf(text + at, sizeof text - at, "%s%s", at != 0 ? " " : "", info.name);
			if (n < 0 || (size_t)n >= sizeof text - at)
			{
				break;
			}
			at += (size_t)n;
		} while (d->table.find_next(d->table.ctx, search, &info) == DD_OK);
	}
	return dd_string_make((const uint8_t*)text, at);
}

/* ---- The instance ------------------------------------------------------------------------------------------ */

/* Room for a folder host, aligned as an allocator's block is. */
static uint64_t host_storage[(size_t)512 * 1024 / sizeof(uint64_t)];

static dd_status refusable_search(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	const folder_drive* d = (const folder_drive*)ctx;
	const dos_folder_host_config config = {alloc};
	dos_folder_host* h = NULL;
	dd_status status = dos_folder_host_create(&config, alloc, &h, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	status = dos_folder_host_set_root(h, dos_folder_host_root(d->host));
	if (status == DD_OK)
	{
		const dos_host table = dos_folder_host_table(h);
		uint32_t search = 0;
		dos_file_info info;
		status = table.find_first(table.ctx, dos_test_str("C:\\*.*"), 0x10, &search, &info);
		if (status == DD_OK)
		{
			uint32_t count = 1;
			while (table.find_next(table.ctx, search, &info) == DD_OK)
			{
				++count;
			}
			/* Every entry is found, the folder and its parent among them: a refusal fails the search rather than
			   cutting it short. */
			DD_EXPECT_EQ_U64(t, 15, count);
		}
	}
	dos_folder_host_destroy(h, alloc);
	return status;
}

static dd_status refusable_copy(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	const folder_drive* d = (const folder_drive*)ctx;
	const dos_folder_host_config config = {alloc};
	dos_folder_host* h = NULL;
	dd_status status = dos_folder_host_create(&config, alloc, &h, NULL);
	if (status != DD_OK)
	{
		return status;
	}
	status = dos_folder_host_set_root(h, dos_folder_host_root(d->host));
	if (status == DD_OK)
	{
		const dos_host table = dos_folder_host_table(h);
		status = table.file_copy(table.ctx, dos_test_str("C:\\README.TXT"), dos_test_str("C:\\COPY.TXT"));
		/* The copy goes again, so that every run makes the same allocations as the first: the target not there. */
		if (status == DD_OK)
		{
			status = table.file_delete(table.ctx, dos_test_str("C:\\COPY.TXT"));
		}
	}
	dos_folder_host_destroy(h, alloc);
	return status;
}

static void test_instance(dd_test* t)
{
	/* In a block the caller supplies: the current folder is the drive, and nothing is allocated until it lists. */
	const size_t size = dos_folder_host_size();
	if (!DD_EXPECT(t, size <= sizeof host_storage))
	{
		return;
	}
	const uint64_t asked = t->tally.asked;
	const dos_folder_host_config config = {t->alloc};
	dos_folder_host* h = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 dos_folder_host_init(dd_slice_u8_make((uint8_t*)host_storage, size / 2), &config, &h, NULL));
	DD_EXPECT(t, h == NULL);
	DD_EXPECT_OK(t, dos_folder_host_init(dd_slice_u8_make((uint8_t*)host_storage + 1, size), &config, &h, NULL));
	if (h != NULL)
	{
		DD_EXPECT(t, dos_folder_host_root(h).len != 0);
		DD_EXPECT(t, dos_folder_host_owner(h) == NULL);
		uint32_t owner = 0;
		dos_folder_host_set_owner(h, &owner);
		DD_EXPECT(t, dos_folder_host_owner(h) == &owner);
		dos_folder_host_close(h);
	}
	DD_EXPECT_EQ_U64(t, asked, t->tally.asked);

	/* From the allocator: one block, given back whole. */
	const uint64_t live = t->tally.live_count;
	h = NULL;
	DD_EXPECT_OK(t, dos_folder_host_create(&config, t->alloc, &h, NULL));
	DD_EXPECT_EQ_U64(t, live + 1, t->tally.live_count);
	dos_folder_host_destroy(h, t->alloc);
	DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
	dos_folder_host_destroy(NULL, t->alloc);

	/* Every allocation a host, a search and a copy make, refused in turn: a copy refused leaves nothing beside its
	   target. */
	folder_drive d;
	if (drive_make(t, &d))
	{
		dd_test_refuse_each(t, refusable_search, &d);
		dd_test_refuse_each(t, refusable_copy, &d);
		DD_EXPECT_EQ_U64(t, 0, dos_scratch_count_prefixed(&d.scratch, "drive", "dos-copy-"));
	}
	drive_free(t, &d);
}

/* A file cannot be the drive, nor a folder that is not there, nor a path past what the host takes. */
static void test_root(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		uint8_t storage[DOS_SCRATCH_PATH_MAX];
		const dd_string root = dos_folder_host_root(d.host);
		DD_EXPECT(t, root.len >= 5 && memcmp(root.p + root.len - 5, "drive", 5) == 0);
		const dd_string file = dos_scratch_path(&d.scratch, "drive/GAME.EXE",
		                                        dd_slice_u8_make(storage, sizeof storage));
		DD_EXPECT_STATUS(t, DD_NOT_DIRECTORY, dos_folder_host_set_root(d.host, file));
		const dd_string missing = dos_scratch_path(&d.scratch, "drive/missing",
		                                           dd_slice_u8_make(storage, sizeof storage));
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, dos_folder_host_set_root(d.host, missing));
		static uint8_t long_path[DOS_FOLDER_PATH_MAX + 16];
		memset(long_path, 'a', sizeof long_path);
		DD_EXPECT_STATUS(t, DD_TOO_LARGE,
		                 dos_folder_host_set_root(d.host, dd_string_make(long_path, sizeof long_path)));
		DD_EXPECT(t, dd_string_eq(root, dos_folder_host_root(d.host))); /* the drive is left as it was */
		DD_EXPECT(t, has(&d, "C:\\GAME.EXE"));

		/* Give the mounted directory a different date from the host parent. */
		DD_EXPECT_OK(t, sys_path_set_times(root, SYS_TIME_UNSET, INT64_C(132223104000000000), SYS_TIME_UNSET, NULL));
		uint32_t search = 0;
		dos_file_info self = {0};
		dos_file_info parent = {0};
		if (DD_EXPECT_OK(t, d.table.find_first(d.table.ctx, dos_test_str("C:\\*.*"), 0x10, &search, &self)))
		{
			DD_EXPECT_OK(t, d.table.find_next(d.table.ctx, search, &parent));
			DD_EXPECT_STR(t, ".", dd_string_cstr(self.name));
			DD_EXPECT_STR(t, "..", dd_string_cstr(parent.name));
			DD_EXPECT_EQ_U64(t, self.dos_date, parent.dos_date);
			d.table.find_close(d.table.ctx, search);
		}
	}
	drive_free(t, &d);
}

/* The names DOS sees, in the order Windows lists them: by the host's name, ignoring case, after the folder itself and
   its parent. */
static void test_names(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		const char* all_files =
			"A.B FILE.TXT FILE1.TXT GAME.EXE LONGFI~1.TEX LONGFI~2.TEX MIXED.DAT MYFILE~1.TXT NOEXT README.TXT";
		/* Everything in upper case and 8.3, a long name by its alias. */
		DD_EXPECT_STR(t,
		              ". .. A.B FILE.TXT FILE1.TXT GAME.EXE LONGDI~1 LONGFI~1.TEX LONGFI~2.TEX LOWER MIXED.DAT "
		              "MYFILE~1.TXT NOEXT README.TXT SUBDIR",
		              names(&d, "C:\\*.*", 0x10));
		DD_EXPECT_STR(t, all_files, names(&d, "C:\\*.*", 0)); /* a search for files leaves the directories out */
		DD_EXPECT_STR(t, all_files, names(&d, "C:\\*", 0));   /* * is every name */
		DD_EXPECT_STR(t, all_files, names(&d, "C:\\????????.???", 0)); /* so is ????????.??? */
		DD_EXPECT_STR(t, "FILE.TXT FILE1.TXT MYFILE~1.TXT README.TXT", names(&d, "C:\\*.TXT", 0));
		/* A ? matches one character, or none at its end. */
		DD_EXPECT_STR(t, "FILE.TXT FILE1.TXT", names(&d, "C:\\FILE?.TXT", 0));
		DD_EXPECT_STR(t, "NOEXT", names(&d, "C:\\*.", 0)); /* the names with no extension */
		DD_EXPECT_STR(t, ". .. LONGDI~1 LOWER NOEXT SUBDIR", names(&d, "C:\\*.", 0x10)); /* a directory can be one */
		DD_EXPECT_STR(t, "GAME.EXE", names(&d, "C:\\G*.*", 0));                          /* a name starts a pattern */
		DD_EXPECT_STR(t, "LONGFI~1.TEX LONGFI~2.TEX", names(&d, "C:\\*.TEXT", 0));       /* matching a long name too */
		DD_EXPECT_STR(t, "GAME.EXE", names(&d, "C:\\GAME.EXE", 0));                      /* a search for one name */
		DD_EXPECT_STR(t, "README.TXT", names(&d, "C:\\readme.txt", 0));         /* whatever case either is in */
		DD_EXPECT_STR(t, "", names(&d, "C:\\NOPE.*", 0));                       /* nothing matched */
		DD_EXPECT_STR(t, "SUBDIR", names(&d, "C:\\SUBDIR", 0x10));              /* a directory is found */
		DD_EXPECT_STR(t, "", names(&d, "C:\\SUBDIR", 0));                       /* but not asking for files */
		DD_EXPECT_STR(t, ". .. INNER.TXT", names(&d, "C:\\SUBDIR\\*.*", 0x10)); /* itself and its parent */
		DD_EXPECT_STR(t, "DEEP.TXT", names(&d, "C:\\LOWER\\*.*", 0));           /* a directory, whatever its case */
		DD_EXPECT_STR(t, "X.TXT", names(&d, "C:\\LONGDI~1\\*.*", 0));           /* and by its alias */
		DD_EXPECT_STR(t, "", names(&d, "C:\\****************.NOMATCH", 0));     /* no backtracking blowup */
	}
	drive_free(t, &d);
}

/* Whether the file at a host path holds text. */
static bool host_file_holds(dd_string path, const char* text)
{
	static uint8_t bytes[256];
	size_t size = 0;
	return sys_file_read_all(path, dd_slice_u8_make(bytes, sizeof bytes), &size, NULL) == DD_OK &&
	       dd_string_eq(dd_string_make(bytes, size), dos_test_str(text));
}

static void test_info(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		dos_file_info info;
		/* A file's name, size and attributes; a new one is marked for archiving. */
		DD_EXPECT(t, info_of(&d, "C:\\GAME.EXE", &info) == DD_OK && strcmp(info.name, "GAME.EXE") == 0 &&
		                 info.size == 2 && !info.directory && info.attributes == 0x20);
		/* A file is found whatever its case. */
		DD_EXPECT(t, info_of(&d, "C:\\README.TXT", &info) == DD_OK && strcmp(info.name, "README.TXT") == 0 &&
		                 info.size == 7);
		/* A directory's information. */
		DD_EXPECT(t, info_of(&d, "C:\\SUBDIR", &info) == DD_OK && info.directory && info.attributes == 0x10 &&
		                 strcmp(info.name, "SUBDIR") == 0);
		/* A long name is found by its alias, and by itself, which DOS then knows by the alias. */
		DD_EXPECT(t, info_of(&d, "C:\\LONGFI~2.TEX", &info) == DD_OK && strcmp(info.name, "LONGFI~2.TEX") == 0 &&
		                 info.size == 7);
		DD_EXPECT(t, info_of(&d, "C:\\LONGFILENAME.TEXT", &info) == DD_OK && strcmp(info.name, "LONGFI~1.TEX") == 0 &&
		                 info.size == 5);
		/* A long directory is reached either way. */
		DD_EXPECT(t, has(&d, "C:\\LONG DIRECTORY\\X.TXT") && info_of(&d, "C:\\LONGDI~1\\X.TXT", &info) == DD_OK &&
		                 strcmp(info.name, "X.TXT") == 0);
		/* A path can use either slash and leave the drive out. */
		DD_EXPECT(t, has(&d, "C:/SUBDIR/INNER.TXT") && has(&d, "\\SUBDIR\\INNER.TXT"));
		/* A path that climbs above the root is refused. */
		uint32_t handle = 0;
		DD_EXPECT(t, !has(&d, "C:\\..\\OUTSIDE.TXT") &&
		                 open_file(&d, "C:\\SUBDIR\\..\\..\\OUTSIDE.TXT", DOS_OPEN_READ, &handle) != DD_OK);
		/* Which directories exist. */
		DD_EXPECT(t, directory_exists(&d, "C:\\") && directory_exists(&d, "C:\\LOWER") &&
		                 directory_exists(&d, "C:\\LONGDI~1") && !directory_exists(&d, "C:\\GAME.EXE") &&
		                 !directory_exists(&d, "C:\\NOPE"));

		/* A DOS path is the host's file, whatever its case, and an alias is the long name's file. */
		static uint8_t host_path[DOS_FOLDER_PATH_MAX];
		size_t length = 0;
		DD_EXPECT_OK(t, dos_folder_host_to_host_path(d.host, dos_test_str("C:\\LOWER\\DEEP.TXT"),
		                                             dd_slice_u8_make(host_path, sizeof host_path), &length));
		DD_EXPECT(t, host_file_holds(dd_string_make(host_path, length), "deep"));
		DD_EXPECT_OK(t, dos_folder_host_to_host_path(d.host, dos_test_str("C:\\LONGFI~2.TEX"),
		                                             dd_slice_u8_make(host_path, sizeof host_path), &length));
		DD_EXPECT(t, host_file_holds(dd_string_make(host_path, length), "second!"));
		DD_EXPECT_EQ_U64(t, 0, host_path[length]);
		/* A path out of the folder has no host path. */
		DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
		                 dos_folder_host_to_host_path(d.host, dos_test_str("C:\\..\\OUTSIDE.TXT"),
		                                              dd_slice_u8_make(host_path, sizeof host_path), &length));
		/* Too small a buffer: the bytes it needs, its NUL included, and nothing written. */
		uint8_t few[4];
		memset(few, 0x55, sizeof few);
		size_t needed = 0;
		DD_EXPECT_STATUS(t, DD_TOO_SMALL,
		                 dos_folder_host_to_host_path(d.host, dos_test_str("C:\\GAME.EXE"),
		                                              dd_slice_u8_make(few, sizeof few), &needed));
		DD_EXPECT(t, needed > sizeof few && few[0] == 0x55 && few[3] == 0x55);
		DD_EXPECT_OK(t, dos_folder_host_to_host_path(d.host, dos_test_str("C:\\GAME.EXE"),
		                                             dd_slice_u8_make(host_path, needed), &length));
		DD_EXPECT_EQ_U64(t, needed, length + 1);

		/* A long name is opened by its alias. */
		uint8_t text[16];
		DD_EXPECT_OK(t, open_file(&d, "C:\\LONGFI~2.TEX", DOS_OPEN_READ, &handle));
		DD_EXPECT(t,
		          read_from(&d, handle, dd_slice_u8_make(text, sizeof text)) == 7 && memcmp(text, "second!", 7) == 0);
		close_file(&d, handle);
	}
	drive_free(t, &d);
}

/* Reading, writing, seeking and cutting a file short; a file open twice, deleted and renamed while open. */
static void test_files(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		dos_file_info info;
		uint32_t created = 0;
		DD_EXPECT_OK(t, create_file(&d, "C:\\NEW.DAT", 0, &created));
		DD_EXPECT_EQ_U64(t, 11, write_to(&d, created, "hello world"));
		DD_EXPECT_EQ_U64(t, 11, seek_to(&d, created, 0, DOS_SEEK_END)); /* a seek to the end is its length */
		DD_EXPECT_EQ_U64(t, 5, seek_to(&d, created, 5, DOS_SEEK_START));
		DD_EXPECT_OK(t, d.table.file_truncate(d.table.ctx, created)); /* cut short at its position */
		close_file(&d, created);
		DD_EXPECT(t, info_of(&d, "C:\\NEW.DAT", &info) == DD_OK && info.size == 5); /* and stays that length */
		DD_EXPECT(t, dos_scratch_has_spelling(&d.scratch, "drive", "NEW.DAT"));     /* made with the name DOS gave it */

		/* LINK makes its map file and then opens it again; a handle writes what another one reads, and the file can
		   go while both are open. */
		uint32_t writer = 0;
		uint32_t reader = 0;
		DD_EXPECT_OK(t, open_file(&d, "C:\\NEW.DAT", DOS_OPEN_READ_WRITE, &writer));
		DD_EXPECT_OK(t, open_file(&d, "C:\\NEW.DAT", DOS_OPEN_READ, &reader));
		(void)seek_to(&d, writer, 0, DOS_SEEK_END);
		DD_EXPECT_EQ_U64(t, 1, write_to(&d, writer, "!"));
		uint8_t text[16];
		DD_EXPECT(t, read_from(&d, reader, dd_slice_u8_make(text, sizeof text)) == 6 && memcmp(text, "hello!", 6) == 0);
		DD_EXPECT_OK(t, d.table.file_delete(d.table.ctx, dos_test_str("C:\\NEW.DAT")));
		(void)seek_to(&d, reader, 0, DOS_SEEK_START);
		DD_EXPECT_EQ_U64(t, 6, read_from(&d, reader, dd_slice_u8_make(text, sizeof text))); /* it still reads */
		close_file(&d, writer);
		close_file(&d, reader);
		DD_EXPECT(t, !has(&d, "C:\\NEW.DAT")); /* until it is closed */

		/* A file another handle has open can be renamed, and is found by its new name. */
		uint32_t renamed = 0;
		DD_EXPECT_OK(t, create_file(&d, "C:\\REN.DAT", 0, &renamed));
		DD_EXPECT_OK(t, rename_file(&d, "C:\\REN.DAT", "C:\\RENAMED.DAT"));
		close_file(&d, renamed);
		DD_EXPECT(t, has(&d, "C:\\RENAMED.DAT") && !has(&d, "C:\\REN.DAT"));
		/* A file is not renamed over another. */
		DD_EXPECT(t, rename_file(&d, "C:\\RENAMED.DAT", "C:\\GAME.EXE") != DD_OK && has(&d, "C:\\RENAMED.DAT") &&
		                 info_of(&d, "C:\\GAME.EXE", &info) == DD_OK && info.size == 2);
		/* A rename can move a file to another directory, and a directory can be renamed. */
		DD_EXPECT(t, rename_file(&d, "C:\\RENAMED.DAT", "C:\\SUBDIR\\MOVED.DAT") == DD_OK &&
		                 has(&d, "C:\\SUBDIR\\MOVED.DAT"));
		DD_EXPECT(t, rename_file(&d, "C:\\SUBDIR", "C:\\SUBDIR2") == DD_OK && directory_exists(&d, "C:\\SUBDIR2") &&
		                 rename_file(&d, "C:\\SUBDIR2", "C:\\SUBDIR") == DD_OK);

		/* A file made again replaces the one DOS knows by that name, whatever its case. */
		uint32_t again = 0;
		DD_EXPECT_OK(t, create_file(&d, "C:\\LOWER\\DEEP.TXT", 0, &again));
		close_file(&d, again);
		DD_EXPECT_EQ_U64(t, 1, dos_scratch_count_named(&d.scratch, "drive/lower", "DEEP.TXT"));
		DD_EXPECT(t, info_of(&d, "C:\\LOWER\\DEEP.TXT", &info) == DD_OK && info.size == 0);
	}
	drive_free(t, &d);
}

/* Read-only on every system; hidden, system and archive where the system keeps them. */
static void test_attributes(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		dos_file_info info = {0};
		DD_EXPECT(t, set_attributes(&d, "C:\\GAME.EXE", 0x01) == DD_OK && info_of(&d, "C:\\GAME.EXE", &info) == DD_OK &&
		                 info.attributes == 0x01);
		/* A read-only file asked for with write access is opened to read, and cannot be written. */
		uint32_t read_only = 0;
		DD_EXPECT_OK(t, open_file(&d, "C:\\GAME.EXE", DOS_OPEN_READ_WRITE, &read_only));
		DD_EXPECT(t, write_to(&d, read_only, "x") == SIZE_MAX);
		close_file(&d, read_only);
		uint32_t handle = 0;
		DD_EXPECT(t, create_file(&d, "C:\\GAME.EXE", 0, &handle) != DD_OK); /* nor made again */
		DD_EXPECT(t,
		          d.table.file_delete(d.table.ctx, dos_test_str("C:\\GAME.EXE")) != DD_OK && has(&d, "C:\\GAME.EXE"));
		static const uint8_t attributes[] = {0x02, 0x04, 0x06, 0x20, 0x00};
		for (size_t i = 0; i < sizeof attributes / sizeof attributes[0]; ++i)
		{
			DD_EXPECT(t, set_attributes(&d, "C:\\GAME.EXE", attributes[i]) == DD_OK &&
			                 info_of(&d, "C:\\GAME.EXE", &info) == DD_OK);
			DD_EXPECT_EQ_U64(t, attributes[i], info.attributes);
		}
		/* A directory can be hidden, and stays a directory. */
		DD_EXPECT(t, set_attributes(&d, "C:\\SUBDIR", 0x02) == DD_OK && info_of(&d, "C:\\SUBDIR", &info) == DD_OK &&
		                 info.attributes == 0x12 && set_attributes(&d, "C:\\SUBDIR", 0) == DD_OK &&
		                 info_of(&d, "C:\\SUBDIR", &info) == DD_OK && info.attributes == 0x10);
		/* A read-only directory still takes new files and gives them up, as on Windows, but is not removed until it is
		   read-only no more. */
		DD_EXPECT(t, d.table.make_directory(d.table.ctx, dos_test_str("C:\\LOCKED")) == DD_OK &&
		                 set_attributes(&d, "C:\\LOCKED", 0x01) == DD_OK && info_of(&d, "C:\\LOCKED", &info) == DD_OK &&
		                 info.attributes == 0x11);
		uint32_t inside = 0;
		DD_EXPECT_OK(t, create_file(&d, "C:\\LOCKED\\NEW.TXT", 0, &inside));
		close_file(&d, inside);
		DD_EXPECT_OK(t, d.table.file_delete(d.table.ctx, dos_test_str("C:\\LOCKED\\NEW.TXT")));
		DD_EXPECT(t, d.table.remove_directory(d.table.ctx, dos_test_str("C:\\LOCKED")) != DD_OK &&
		                 directory_exists(&d, "C:\\LOCKED"));
		DD_EXPECT(t, set_attributes(&d, "C:\\LOCKED", 0) == DD_OK &&
		                 d.table.remove_directory(d.table.ctx, dos_test_str("C:\\LOCKED")) == DD_OK);
		/* A hidden file is listed whatever a search asks for, as Windows lists it. */
		uint32_t hidden = 0;
		DD_EXPECT_OK(t, create_file(&d, "C:\\HIDDEN.DAT", 0, &hidden));
		close_file(&d, hidden);
		DD_EXPECT_OK(t, set_attributes(&d, "C:\\HIDDEN.DAT", 0x02));
		DD_EXPECT_STR(t, "HIDDEN.DAT", names(&d, "C:\\HIDDEN.DAT", 0));
		/* file_create gives hidden and system. */
		uint32_t made = 0;
		DD_EXPECT_OK(t, create_file(&d, "C:\\HIDSYS.DAT", 0x06, &made));
		close_file(&d, made);
		DD_EXPECT(t, info_of(&d, "C:\\HIDSYS.DAT", &info) == DD_OK && (info.attributes & 0x06) == 0x06);

		/* A file written after it was renamed is the one marked for archiving, not another that has taken its old
		   name. */
		uint32_t moved = 0;
		uint32_t other = 0;
		DD_EXPECT_OK(t, create_file(&d, "C:\\FIRST.DAT", 0, &moved));
		DD_EXPECT_OK(t, create_file(&d, "C:\\SECOND.DAT", 0, &other));
		DD_EXPECT_EQ_U64(t, 3, write_to(&d, other, "xyz"));
		close_file(&d, other);
		DD_EXPECT_OK(t, rename_file(&d, "C:\\FIRST.DAT", "C:\\THIRD.DAT"));
		DD_EXPECT_OK(t, rename_file(&d, "C:\\SECOND.DAT", "C:\\FIRST.DAT"));
		DD_EXPECT_OK(t, set_attributes(&d, "C:\\THIRD.DAT", 0)); /* Windows marks a file it renames */
		DD_EXPECT_OK(t, set_attributes(&d, "C:\\FIRST.DAT", 0));
		DD_EXPECT_EQ_U64(t, 1, write_to(&d, moved, "!"));
		close_file(&d, moved);
		DD_EXPECT(t, info_of(&d, "C:\\THIRD.DAT", &info) == DD_OK && info.size == 1 && (info.attributes & 0x20) != 0);
		DD_EXPECT(t, info_of(&d, "C:\\FIRST.DAT", &info) == DD_OK && info.size == 3 && (info.attributes & 0x20) == 0);
	}
	drive_free(t, &d);
}

/* A copy keeps the date, as COPY does. */
static void test_copy(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		DD_EXPECT_OK(t, dos_scratch_age(&d.scratch, "drive/GAME.EXE", INT64_C(40) * 24 * 3600));
		dos_file_info original;
		dos_file_info copy;
		DD_EXPECT(t, copy_file(&d, "C:\\GAME.EXE", "C:\\COPY.EXE") == DD_OK &&
		                 info_of(&d, "C:\\GAME.EXE", &original) == DD_OK &&
		                 info_of(&d, "C:\\COPY.EXE", &copy) == DD_OK && copy.size == original.size &&
		                 copy.dos_date == original.dos_date && copy.dos_time == original.dos_time);
		/* A copy replaces a file of its name, but not a read-only one. */
		DD_EXPECT(t, copy_file(&d, "C:\\README.TXT", "C:\\COPY.EXE") == DD_OK &&
		                 info_of(&d, "C:\\COPY.EXE", &copy) == DD_OK && copy.size == 7);
		DD_EXPECT(t, set_attributes(&d, "C:\\COPY.EXE", 0x01) == DD_OK &&
		                 copy_file(&d, "C:\\GAME.EXE", "C:\\COPY.EXE") != DD_OK &&
		                 info_of(&d, "C:\\COPY.EXE", &copy) == DD_OK && copy.size == 7 &&
		                 set_attributes(&d, "C:\\COPY.EXE", 0x20) == DD_OK);
		/* A copy has the attributes of what it copied, and is marked for archiving. */
		DD_EXPECT(t, set_attributes(&d, "C:\\README.TXT", 0x06) == DD_OK &&
		                 copy_file(&d, "C:\\README.TXT", "C:\\COPY2.TXT") == DD_OK &&
		                 info_of(&d, "C:\\COPY2.TXT", &copy) == DD_OK && copy.attributes == 0x26 &&
		                 set_attributes(&d, "C:\\README.TXT", 0x20) == DD_OK);
		DD_EXPECT(t, copy_file(&d, "C:\\NOPE.TXT", "C:\\NOPE2.TXT") != DD_OK); /* not there, not copied */
		/* A file is not copied over itself. */
		DD_EXPECT(t, copy_file(&d, "C:\\README.TXT", "C:\\README.TXT") != DD_OK &&
		                 info_of(&d, "C:\\README.TXT", &copy) == DD_OK && copy.size == 7);
		/* A copy leaves no temporary file beside its target. */
		DD_EXPECT_EQ_U64(t, 0, dos_scratch_count_prefixed(&d.scratch, "drive", "dos-copy-"));
	}
	drive_free(t, &d);
}

static int32_t distance(int32_t a, int32_t b)
{
	return a > b ? a - b : b - a;
}

/* The local wall clock, and the date a file made now is given. */
static void test_clock(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		dos_wall_time wall;
		memset(&wall, 0, sizeof wall);
		d.table.clock(d.table.ctx, &wall);
		DD_EXPECT(t, wall.year >= 2024 && wall.month >= 1 && wall.month <= 12 && wall.day >= 1 && wall.day <= 31 &&
		                 wall.weekday <= 6 && wall.hour <= 23 && wall.minute <= 59 && wall.second <= 59 &&
		                 wall.hundredths <= 99);
		dos_wall_time again;
		dos_folder_host_clock(d.host, &again);
		DD_EXPECT(t, again.year == wall.year);
		uint32_t made = 0;
		DD_EXPECT_OK(t, create_file(&d, "C:\\NOW.DAT", 0, &made));
		close_file(&d, made);
		dos_file_info info;
		DD_EXPECT_OK(t, info_of(&d, "C:\\NOW.DAT", &info));
		const int32_t clock_seconds = (int32_t)wall.hour * 3600 + (int32_t)wall.minute * 60 + (int32_t)wall.second;
		const int32_t file_seconds = (int32_t)(info.dos_time >> 11) * 3600 + (int32_t)((info.dos_time >> 5) & 63) * 60 +
		                             (int32_t)(info.dos_time & 31) * 2;
		DD_EXPECT_EQ_U64(t, (uint32_t)(wall.year - 1980) << 9 | (uint32_t)wall.month << 5 | wall.day, info.dos_date);
		DD_EXPECT(t, distance(file_seconds, clock_seconds) <= 4);
	}
	drive_free(t, &d);
}

static uint32_t capped(uint64_t bytes)
{
	return bytes > 0x7fffffffu ? 0x7fffffffu : (uint32_t)bytes;
}

/* Directories, the free space, and how many searches can be open at once. */
static void test_directories(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		/* A directory is made with the name DOS gave it, but not over one that is there, whatever its case; it is
		   removed, but not while it holds files. */
		DD_EXPECT(t, d.table.make_directory(d.table.ctx, dos_test_str("C:\\NEWDIR")) == DD_OK &&
		                 directory_exists(&d, "C:\\NEWDIR") && dos_scratch_has_spelling(&d.scratch, "drive", "NEWDIR"));
		DD_EXPECT(t, d.table.make_directory(d.table.ctx, dos_test_str("C:\\NEWDIR")) != DD_OK &&
		                 d.table.make_directory(d.table.ctx, dos_test_str("C:\\LOWER")) != DD_OK);
		DD_EXPECT(t, d.table.remove_directory(d.table.ctx, dos_test_str("C:\\NEWDIR")) == DD_OK &&
		                 !directory_exists(&d, "C:\\NEWDIR"));
		DD_EXPECT(t, d.table.remove_directory(d.table.ctx, dos_test_str("C:\\SUBDIR")) != DD_OK);

		/* The free space is the volume's, read by sys either side of the host's call and capped at 31 bits. */
		DD_EXPECT(t, d.table.free_space(d.table.ctx) > 0);
		const dd_string root = dos_folder_host_root(d.host);
		uint64_t before = 0;
		uint64_t after = 0;
		uint64_t total = 0;
		const dd_status asked = sys_volume_space(root, &before, &total, NULL);
		const uint32_t space = d.table.free_space(d.table.ctx);
		const dd_status asked_again = sys_volume_space(root, &after, &total, NULL);
		DD_EXPECT(t, asked == DD_OK && asked_again == DD_OK);
		DD_EXPECT(t,
		          space >= capped(before < after ? before : after) && space <= capped(before > after ? before : after));

		/* A root that has gone leaves the system nothing to ask, so the host reports 32 MB. */
		const dos_folder_host_config config = {t->alloc};
		dos_folder_host* vanished = NULL;
		if (DD_EXPECT_OK(t, dos_folder_host_create(&config, t->alloc, &vanished, NULL)) &&
		    dos_scratch_make_folder(t, &d.scratch, "gone"))
		{
			uint8_t storage[DOS_SCRATCH_PATH_MAX];
			const dd_string gone = dos_scratch_path(&d.scratch, "gone", dd_slice_u8_make(storage, sizeof storage));
			DD_EXPECT_OK(t, dos_folder_host_set_root(vanished, gone));
			DD_EXPECT_OK(t, sys_dir_remove(gone, NULL));
			const dos_host table = dos_folder_host_table(vanished);
			DD_EXPECT_EQ_U64(t, 0x02000000, table.free_space(table.ctx));
		}
		dos_folder_host_destroy(vanished, t->alloc);

		/* As many searches can be open at once as DOS keeps. */
		uint32_t searches[DOS_HOST_SEARCHES];
		bool all = true;
		for (size_t i = 0; i < DOS_HOST_SEARCHES; ++i)
		{
			dos_file_info info;
			searches[i] = UINT32_MAX;
			all = d.table.find_first(d.table.ctx, dos_test_str("C:\\*.*"), 0, &searches[i], &info) == DD_OK && all;
		}
		DD_EXPECT(t, all);
		for (size_t i = 0; i < DOS_HOST_SEARCHES; ++i)
		{
			d.table.find_close(d.table.ctx, searches[i]);
		}
		d.table.find_close(d.table.ctx, searches[0]); /* one closed already is passed over */
	}
	drive_free(t, &d);
}

/* The lines a log was given, the last of them kept. */
typedef struct log_lines
{
	uint32_t count;
	char last[256];
} log_lines;

static void keep_line(void* owner, dd_string line)
{
	log_lines* lines = (log_lines*)owner;
	const size_t n = line.len < sizeof lines->last - 1 ? line.len : sizeof lines->last - 1;
	if (n != 0)
	{
		memcpy(lines->last, line.p, n);
	}
	lines->last[n] = '\0';
	++lines->count;
}

/* The verbose lines go to the log the application sets, and only while the host is verbose. */
static void test_log(dd_test* t)
{
	folder_drive d;
	if (drive_make(t, &d))
	{
		log_lines lines;
		memset(&lines, 0, sizeof lines);
		dos_folder_host_set_owner(d.host, &lines);
		dos_folder_host_set_log(d.host, keep_line);
		uint32_t quiet = 0;
		DD_EXPECT_OK(t, open_file(&d, "C:\\GAME.EXE", DOS_OPEN_READ, &quiet));
		close_file(&d, quiet);
		DD_EXPECT_EQ_U64(t, 0, lines.count); /* nothing until it is verbose */
		dos_folder_host_set_verbose(d.host, true);
		uint32_t logged = 0;
		DD_EXPECT_OK(t, open_file(&d, "C:\\GAME.EXE", DOS_OPEN_READ, &logged));
		close_file(&d, logged);
		/* An open is logged with its DOS path and the handle it got. */
		char expected[64];
		(void)snprintf(expected, sizeof expected, "open C:\\GAME.EXE -> %" PRIu32, logged);
		DD_EXPECT_EQ_U64(t, 1, lines.count);
		DD_EXPECT_STR(t, expected, dd_string_cstr(lines.last));
		dos_folder_host_set_verbose(d.host, false);
		dos_folder_host_set_log(d.host, NULL);
	}
	drive_free(t, &d);
}

/* Files in a folder of the host's, made, written, read back, deleted and gone; calls through a table of pointers; and
   a program that ends with AH=4Ch from below main - compiled for each processor. */
static void test_program_files(dd_test* t)
{
	static const dos_test_cpu cpus[] = {DOS_TEST_8086, DOS_TEST_386};
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		folder_drive d;
		if (drive_make(t, &d))
		{
			const dos_test_outcome out = dos_test_run(t, dos_test_program_for(t, "files", cpus[i]),
			                                          dos_test_model(cpus[i]), &d.table);
			DD_EXPECT(t, out.loaded && out.exited);
			DD_EXPECT_EQ_U64(t, 42, out.exit_code);
			DD_EXPECT(t, !dos_scratch_exists(&d.scratch, "drive/ROUND.TXT"));
		}
		drive_free(t, &d);
	}
}

/* A scratch folder a killed run left - last written a day ago or more - is removed when the next is made, with what it
   holds; a newer one, which a run still going may own, is left alone. */
static void test_abandoned(dd_test* t)
{
	dos_scratch left;
	dos_scratch running;
	dos_scratch next;
	memset(&running, 0, sizeof running);
	memset(&next, 0, sizeof next);
	if (dos_scratch_make(t, &left) && dos_scratch_make(t, &running) &&
	    dos_scratch_write(t, &left, "left.txt", "left") &&
	    DD_EXPECT_OK(t, dos_scratch_age(&left, "", (int64_t)2 * 24 * 60 * 60)) && dos_scratch_make(t, &next))
	{
		DD_EXPECT(t, !dos_scratch_exists(&left, ""));
		DD_EXPECT(t, dos_scratch_is_folder(&running, ""));
		DD_EXPECT(t, dos_scratch_is_folder(&next, ""));
	}
	dos_scratch_remove(&next);
	dos_scratch_remove(&running);
	dos_scratch_remove(&left);
}

static const dd_test_case cases[] = {
	{"instance", test_instance},
	{"root", test_root},
	{"names", test_names},
	{"info", test_info},
	{"files", test_files},
	{"attributes", test_attributes},
	{"copy", test_copy},
	{"clock", test_clock},
	{"directories", test_directories},
	{"log", test_log},
	{"program_files", test_program_files},
	{"abandoned", test_abandoned},
};

const dd_test_suite dos_folder_suite = {"folder", cases, sizeof cases / sizeof cases[0]};
