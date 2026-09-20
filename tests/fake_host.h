/* libdos by Zac Walker
 *
 * A whole drive in memory, for the tests of handles, redirection, COMMAND.COM /C and the shell: files and directories,
 * wildcard searches, a console the test reads back, programs the host stands in for, and what INT 10h wrote. Its
 * table is dos_host's, filled with functions whose ctx is the fake; it has no file_copy, console_ready or trace, so the
 * emulator's own fallbacks run. Paths are the normalised DOS paths the emulator passes, such as "C:\BIN\KID.COM". Its
 * memory comes from the test's tally, and dos_fake_host_destroy gives it all back. */

#ifndef DOS_TEST_FAKE_HOST_H
#define DOS_TEST_FAKE_HOST_H

#include "dd.h"
#include "dd_test.h"
#include "libdos/host.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct dos_fake_host dos_fake_host;

/* A drive holding C:\ alone, made from the test's tally; null, with the test failed, when it cannot be made. */
dos_fake_host* dos_fake_host_create(dd_test* t);

/* Gives back the fake and every file it holds. Null is ignored. */
void dos_fake_host_destroy(dos_fake_host* h);

/* The table the fake is reached through, with the fake as its ctx. */
dos_host dos_fake_host_table(dos_fake_host* h);

/* Makes path a file holding contents, in place of any there: false when the drive is full or the tally refuses. */
bool dos_fake_host_add_file(dos_fake_host* h, const char* path, dd_view_u8 contents);

/* The same, for a NUL-terminated text. */
bool dos_fake_host_add_text(dos_fake_host* h, const char* path, const char* text);

bool dos_fake_host_add_directory(dos_fake_host* h, const char* path);

/* A program the host runs itself when a program asks to EXEC name, giving exit_code. */
bool dos_fake_host_add_native(dos_fake_host* h, const char* name, uint8_t exit_code);

/* Whether the host takes the console - what a program writes to handles 1 and 2, and its input, which is at its end -
   or leaves it to the emulated screen and keyboard, as it does at first. */
void dos_fake_host_take_console(dos_fake_host* h, bool take);

/* Whether handles 0, 1 and 2 are character devices rather than redirected files: at first they are. */
void dos_fake_host_set_terminal(dos_fake_host* h, bool terminal);

bool dos_fake_host_has_file(const dos_fake_host* h, const char* path);
bool dos_fake_host_has_directory(const dos_fake_host* h, const char* path);

/* What the file at path holds, valid until the drive changes; empty, with a null p, when there is no file. */
dd_view_u8 dos_fake_host_file(const dos_fake_host* h, const char* path);

/* Whether path is a file holding exactly text, which is NUL-terminated. */
bool dos_fake_host_file_is(const dos_fake_host* h, const char* path, const char* text);

/* What the console took, what INT 10h wrote, and the tail the last native program was given. */
dd_string dos_fake_host_console(const dos_fake_host* h);
dd_string dos_fake_host_video(const dos_fake_host* h);
dd_string dos_fake_host_native_tail(const dos_fake_host* h);

/* The searches and the files the host has open now. */
uint32_t dos_fake_host_open_searches(const dos_fake_host* h);
uint32_t dos_fake_host_open_files(const dos_fake_host* h);

#endif
