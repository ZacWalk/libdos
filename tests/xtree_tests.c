/* libdos by Zac Walker
 *
 * XTree, from examples/xtree, which ddc builds at build time into a small-model MZ .EXE for the 8086, driven through
 * its interactive commands on the strict 8086 against a real folder through the folder host: scanning, the branch and
 * showall views, sorting, filespecs, tagging, the viewer, copying, renaming, attributes, moving, deleting, directories,
 * batch commands, executing a DOS command, the help and information screens, and quitting to a directory - then the
 * same program on a monochrome adapter, started in a directory its command line names. */

#include "libdos/folder-host.h"

#include "machine-state.h"

#include "folder_suites.h"
#include "scratch.h"
#include "support.h"

#include <string.h>

/* The folder XTree is given, and a folder host on it. */
typedef struct xtree_drive
{
	dos_scratch scratch;
	dos_folder_host* host;
	dos_host table;
} xtree_drive;

static void drive_free(dd_test* t, xtree_drive* d)
{
	dos_folder_host_destroy(d->host, t->alloc);
	d->host = NULL;
	dos_scratch_remove(&d->scratch);
}

static bool drive_make(dd_test* t, xtree_drive* d)
{
	memset(d, 0, sizeof *d);
	if (!dos_scratch_make(t, &d->scratch) || !dos_scratch_make_folder(t, &d->scratch, "ALPHA") ||
	    !dos_scratch_make_folder(t, &d->scratch, "BETA") || !dos_scratch_make_folder(t, &d->scratch, "BETA/SUB") ||
	    !dos_scratch_write(t, &d->scratch, "README.TXT", "Hello 5150 XTree!\r\nSecond line.\r\n") ||
	    !dos_scratch_write(t, &d->scratch, "ALPHA/NOTES.TXT", "Alpha notes\r\n") ||
	    !dos_scratch_write(t, &d->scratch, "ALPHA/DATA.BIN", "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF") ||
	    !dos_scratch_write(t, &d->scratch, "BETA/SUB/DEEP.TXT", "Deep file\r\n"))
	{
		return false;
	}
	const dos_folder_host_config config = {t->alloc};
	if (!DD_EXPECT_OK(t, dos_folder_host_create(&config, t->alloc, &d->host, NULL)))
	{
		return false;
	}
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	if (!DD_EXPECT_OK(t,
	                  dos_folder_host_set_root(d->host, dos_scratch_path(&d->scratch, "",
	                                                                     dd_slice_u8_make(storage, sizeof storage)))))
	{
		return false;
	}
	d->table = dos_folder_host_table(d->host);
	return true;
}

/* XTree loaded on the strict 8086 with the drive as its host: null when it cannot be. */
static dos_machine* xtree_load(dd_test* t, const xtree_drive* d, dd_view_u8 image, const char* command_line)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return NULL;
	}
	dos_machine_set_cpu_model(m, DOS_CPU_I8086_STRICT);
	dos_machine_set_host(m, &d->table);
	if (!DD_EXPECT_OK(t, dos_machine_load_program(m, image, dos_test_str("C:\\XTREE.EXE"), dos_test_str(command_line),
	                                              NULL)))
	{
		dos_test_machine_free(t, m);
		return NULL;
	}
	return m;
}

static void send_key(dos_machine* m, uint8_t scancode, uint8_t character)
{
	dos_machine_push_key(m, scancode, character);
	dos_test_frames_until_exit(m, 4);
}

static void send_text(dos_machine* m, const char* text)
{
	for (const char* p = text; *p != '\0'; ++p)
	{
		dos_machine_push_key(m, 0, (uint8_t)*p);
		dos_test_frames_until_exit(m, 2);
	}
}

static bool shows(dd_test* t, const dos_machine* m, const char* text)
{
	return dos_test_contains(dos_test_screen(t, m), text);
}

static bool attributes_of(const xtree_drive* d, const char* path, uint8_t* attributes)
{
	dos_file_info info;
	if (d->table.file_info(d->table.ctx, dos_test_str(path), &info) != DD_OK)
	{
		return false;
	}
	*attributes = info.attributes;
	return true;
}

/* The keys a session sends, by their scancodes. */
enum
{
	KEY_ESC = 0x01,
	KEY_R = 0x13,
	KEY_T = 0x14,
	KEY_Y = 0x15,
	KEY_U = 0x16,
	KEY_I = 0x17,
	KEY_TAB = 0x0f,
	KEY_Q = 0x10,
	KEY_ENTER = 0x1c,
	KEY_A = 0x1e,
	KEY_S = 0x1f,
	KEY_D = 0x20,
	KEY_F = 0x21,
	KEY_H = 0x23,
	KEY_X = 0x2d,
	KEY_C = 0x2e,
	KEY_V = 0x2f,
	KEY_B = 0x30,
	KEY_N = 0x31,
	KEY_M = 0x32,
	KEY_SLASH = 0x35,
	KEY_SPACE = 0x39,
	KEY_F2 = 0x3c,
	KEY_HOME = 0x47,
	KEY_END = 0x4f,
	KEY_DOWN = 0x50
};

static void test_session(dd_test* t)
{
	const dd_view_u8 image = dos_test_program(t, "xtree.exe");
	/* XTree is a small-model MZ .EXE for the 8086: it does not fit one 64 KiB .COM segment. */
	if (!DD_EXPECT(t, image.len >= 32 && image.p[0] == 'M' && image.p[1] == 'Z'))
	{
		return;
	}
	xtree_drive d;
	dos_machine* m = drive_make(t, &d) ? xtree_load(t, &d, image, "") : NULL;
	if (m == NULL)
	{
		drive_free(t, &d);
		return;
	}
	const dos_scratch* root = &d.scratch;

	/* It scans and shows the directory tree and the disk's statistics. */
	dos_test_frames_until_exit(m, 15);
	DD_EXPECT(t, shows(t, m, "Path: C:\\") && shows(t, m, "ALPHA") && shows(t, m, "BETA") && shows(t, m, "SUB") &&
	                 shows(t, m, "README") && shows(t, m, "DISK Statistics"));

	/* The branch view on BETA lists BETA\SUB\DEEP.TXT. */
	send_key(m, KEY_DOWN, 0);
	send_key(m, KEY_DOWN, 0);
	send_key(m, KEY_B, 'b');
	DD_EXPECT(t, shows(t, m, "[BRANCH:Name]") && shows(t, m, "DEEP") && shows(t, m, "Path: C:\\BETA\\SUB"));
	send_key(m, KEY_ESC, 27);

	/* Showall lists every file on the disk; Tab toggles the ALT menu; the display cycles; files sort by size. */
	send_key(m, KEY_S, 's');
	DD_EXPECT(t, shows(t, m, "[SHOWALL:Name]") && shows(t, m, "DATA") && shows(t, m, "DEEP") && shows(t, m, "NOTES") &&
	                 shows(t, m, "README"));
	send_key(m, KEY_TAB, 9);
	DD_EXPECT(t, shows(t, m, "ALT FILE"));
	send_key(m, KEY_F, 'f'); /* two columns */
	send_key(m, KEY_TAB, 9);
	send_key(m, KEY_F, 'f'); /* one column: date, time and attributes */
	send_key(m, KEY_TAB, 9);
	send_key(m, KEY_S, 's'); /* the sort prompt */
	send_key(m, KEY_S, 's'); /* by size */
	DD_EXPECT(t, shows(t, m, "[SHOWALL:Size]"));
	send_key(m, KEY_TAB, 9);
	send_key(m, KEY_S, 's');
	send_key(m, KEY_N, 'n'); /* back to by name */

	/* A filespec filters the files, and *.* brings them back. */
	send_key(m, KEY_F, 'f');
	send_text(m, "*.TXT");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, shows(t, m, "FILE: *.TXT") && !shows(t, m, "DATA"));
	send_key(m, KEY_F, 'f');
	send_text(m, "*.*");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, shows(t, m, "FILE: *.*") && shows(t, m, "DATA"));

	/* Space tags DATA.BIN, Ctrl+S shows only the tagged files, and Ctrl+U untags them all. */
	send_key(m, KEY_SPACE, ' ');
	send_key(m, KEY_ESC, 27);
	send_key(m, KEY_S, 19);
	DD_EXPECT(t, shows(t, m, "[TAGGED:Name]") && shows(t, m, "DATA") && !shows(t, m, "README"));
	send_key(m, KEY_U, 21);

	/* README.TXT in the viewer: text, hex, and a search. */
	send_key(m, KEY_HOME, 0);
	send_key(m, KEY_ENTER, 13);
	send_key(m, KEY_V, 'v');
	DD_EXPECT(t, shows(t, m, "VIEW: C:\\README.TXT") && shows(t, m, "[TXT]") && shows(t, m, "Hello 5150 XTree!"));
	send_key(m, KEY_H, 'h');
	DD_EXPECT(t, shows(t, m, "[HEX]") && shows(t, m, "00000000:") && shows(t, m, "48 65 6C 6C 6F"));
	send_key(m, KEY_H, 'h');
	send_key(m, KEY_SLASH, '/');
	send_text(m, "Second");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, shows(t, m, "Second line."));
	send_key(m, KEY_ESC, 27);

	/* Copy README.TXT to \ALPHA\COPY.TXT. */
	send_key(m, KEY_C, 'c');
	send_text(m, "COPY.TXT");
	send_key(m, KEY_ENTER, 13);
	send_text(m, "\\ALPHA");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, dos_scratch_is_file(root, "ALPHA/COPY.TXT"));

	/* Rename ALPHA\COPY.TXT, the first of ALPHA's files, to RENAMED.TXT through INT 21h AH=56h. */
	send_key(m, KEY_ESC, 27);
	send_key(m, KEY_HOME, 0);
	send_key(m, KEY_DOWN, 0);
	send_key(m, KEY_ENTER, 13);
	send_key(m, KEY_R, 'r');
	send_text(m, "RENAMED.TXT");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, dos_scratch_is_file(root, "ALPHA/RENAMED.TXT") && !dos_scratch_exists(root, "ALPHA/COPY.TXT"));

	/* Set and clear its read-only attribute. */
	send_key(m, KEY_END, 0);
	send_key(m, KEY_A, 'a');
	send_text(m, "+R");
	send_key(m, KEY_ENTER, 13);
	uint8_t attributes = 0;
	DD_EXPECT(t, attributes_of(&d, "C:\\ALPHA\\RENAMED.TXT", &attributes) && (attributes & 0x01) != 0);
	send_key(m, KEY_A, 'a');
	send_text(m, "-R");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, attributes_of(&d, "C:\\ALPHA\\RENAMED.TXT", &attributes) && (attributes & 0x01) == 0);

	/* Move it to \BETA, keeping its name. */
	send_key(m, KEY_M, 'm');
	send_key(m, KEY_ENTER, 13);
	send_text(m, "\\BETA");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, dos_scratch_is_file(root, "BETA/RENAMED.TXT") && !dos_scratch_exists(root, "ALPHA/RENAMED.TXT"));

	/* And delete it. */
	send_key(m, KEY_ESC, 27);
	send_key(m, KEY_HOME, 0);
	send_key(m, KEY_DOWN, 0);
	send_key(m, KEY_DOWN, 0);
	send_key(m, KEY_ENTER, 13);
	send_key(m, KEY_D, 'd');
	send_key(m, KEY_Y, 'y');
	DD_EXPECT(t, !dos_scratch_exists(root, "BETA/RENAMED.TXT"));

	/* Make a directory, rename it, and remove it. Deleting BETA's last file returned to the directory window. */
	send_key(m, KEY_HOME, 0);
	send_key(m, KEY_M, 'm');
	send_text(m, "NEWDIR");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, dos_scratch_is_folder(root, "NEWDIR"));
	send_key(m, KEY_R, 'r');
	send_text(m, "RENDIR");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, dos_scratch_is_folder(root, "RENDIR") && !dos_scratch_exists(root, "NEWDIR"));
	send_key(m, KEY_D, 'd');
	send_key(m, KEY_Y, 'y');
	DD_EXPECT(t, !dos_scratch_exists(root, "RENDIR"));

	/* Alt+C copies the tagged *.TXT files into \BACKUP, keeping the tree, replacing without asking. */
	send_key(m, KEY_HOME, 0);
	send_key(m, KEY_S, 's');
	send_key(m, KEY_F, 'f');
	send_text(m, "*.TXT");
	send_key(m, KEY_ENTER, 13);
	send_key(m, KEY_T, 20); /* Ctrl+T tags DEEP, NOTES and README */
	send_key(m, KEY_TAB, 9);
	send_key(m, KEY_C, 'c');
	send_text(m, "\\BACKUP");
	send_key(m, KEY_ENTER, 13);
	send_key(m, KEY_Y, 'y');
	dos_test_frames_until_exit(m, 15);
	DD_EXPECT(t, dos_scratch_is_file(root, "BACKUP/README.TXT") &&
	                 dos_scratch_is_file(root, "BACKUP/ALPHA/NOTES.TXT") &&
	                 dos_scratch_is_file(root, "BACKUP/BETA/SUB/DEEP.TXT"));

	/* In the branch of \BACKUP, Ctrl+R renames the tagged files to *.BAK and Ctrl+D deletes them all. */
	send_key(m, KEY_U, 21);
	send_key(m, KEY_F, 'f');
	send_text(m, "*.*");
	send_key(m, KEY_ENTER, 13);
	send_key(m, KEY_ESC, 27);
	send_key(m, KEY_HOME, 0);
	send_key(m, KEY_DOWN, 0);
	send_key(m, KEY_DOWN, 0);
	send_key(m, KEY_B, 'b');
	send_key(m, KEY_T, 20);
	send_key(m, KEY_R, 18);
	send_text(m, "*.BAK");
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, dos_scratch_is_file(root, "BACKUP/README.BAK") &&
	                 dos_scratch_is_file(root, "BACKUP/ALPHA/NOTES.BAK") &&
	                 dos_scratch_is_file(root, "BACKUP/BETA/SUB/DEEP.BAK"));
	send_key(m, KEY_D, 4);
	send_key(m, KEY_N, 'n'); /* not one at a time: all of them */
	dos_test_frames_until_exit(m, 10);
	DD_EXPECT(t, !dos_scratch_exists(root, "BACKUP/README.BAK") &&
	                 !dos_scratch_exists(root, "BACKUP/ALPHA/NOTES.BAK") &&
	                 !dos_scratch_exists(root, "BACKUP/BETA/SUB/DEEP.BAK"));

	/* X runs a DOS command through COMSPEC /C, and the tree is read again once it returns. */
	send_key(m, KEY_HOME, 0);
	send_key(m, KEY_X, 'x');
	send_text(m, "echo ok > EXEC.TXT");
	send_key(m, KEY_ENTER, 13);
	dos_test_frames_until_exit(m, 20);
	send_key(m, KEY_SPACE, ' '); /* "Press any key to return to XTree..." */
	dos_test_frames_until_exit(m, 15);
	DD_EXPECT(t, dos_scratch_is_file(root, "EXEC.TXT") && shows(t, m, "EXEC"));

	/* F2 is the help; Alt+I shows the memory and the video adapter; A reports the space available. */
	send_key(m, KEY_F2, 0);
	DD_EXPECT(t, shows(t, m, "XTREE HELP"));
	send_key(m, KEY_ESC, 27);
	send_key(m, KEY_TAB, 9);
	send_key(m, KEY_I, 'i');
	DD_EXPECT(t, shows(t, m, "Free RAM:") && shows(t, m, "Video:"));
	send_key(m, KEY_SPACE, ' ');
	send_key(m, KEY_A, 'a');
	send_key(m, KEY_ENTER, 13);
	DD_EXPECT(t, shows(t, m, "bytes available"));
	send_key(m, KEY_SPACE, ' ');

	/* Alt+Q quits to the directory selected, ALPHA, with nothing stopped. */
	send_key(m, KEY_HOME, 0);
	send_key(m, KEY_DOWN, 0);
	send_key(m, KEY_TAB, 9);
	send_key(m, KEY_Q, 'q');
	send_key(m, KEY_Y, 'y');
	dos_test_frames_until_exit(m, 20);
	DD_EXPECT(t, dos_machine_exited(m) && dos_machine_exit_code(m) == 0 && dos_machine_error(m)->text[0] == 0);
	DD_EXPECT_STR(t, "\\ALPHA", dd_string_cstr(m->dos.cwd[2]));
	dos_test_machine_free(t, m);
	drive_free(t, &d);
}

/* A monochrome adapter, mode 7 at B000h, and a directory on the command line to start in. */
static void test_mda(dd_test* t)
{
	const dd_view_u8 image = dos_test_program(t, "xtree.exe");
	if (image.len == 0)
	{
		return;
	}
	xtree_drive d;
	dos_machine* m = drive_make(t, &d) ? xtree_load(t, &d, image, "\\ALPHA") : NULL;
	if (m != NULL)
	{
		dos_vga_set_mode(m, 7);
		dos_test_frames_until_exit(m, 15);
		DD_EXPECT(t, shows(t, m, "Path: C:\\ALPHA") && shows(t, m, "NOTES"));
		dos_machine_push_key(m, KEY_TAB, 9);
		dos_test_frames(m, 4);
		dos_machine_push_key(m, KEY_I, 'i');
		dos_test_frames(m, 4);
		DD_EXPECT(t, shows(t, m, "MDA (B000h)"));
		dos_machine_push_key(m, KEY_SPACE, ' ');
		dos_test_frames(m, 4);
		dos_machine_push_key(m, KEY_Q, 'q');
		dos_test_frames(m, 4);
		dos_machine_push_key(m, KEY_Y, 'y');
		dos_test_frames_until_exit(m, 20);
		DD_EXPECT(t, dos_machine_exited(m) && dos_machine_exit_code(m) == 0 && dos_machine_error(m)->text[0] == 0);
	}
	dos_test_machine_free(t, m);
	drive_free(t, &d);
}

static const dd_test_case cases[] = {
	{"session", test_session},
	{"mda", test_mda},
};

const dd_test_suite dos_xtree_suite = {"xtree", cases, sizeof cases / sizeof cases[0]};
