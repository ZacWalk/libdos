/* libdos by Zac Walker
 *
 * A folder of the test's own on the host, under the system's temporary folder, for the folder host's tests: made with
 * a name no other run has, filled through libdesktop's sys layer, looked at, and removed with everything in it. A run
 * that is killed removes nothing, so making a folder first removes the ones killed runs left: those last written a day
 * ago or more. A relative path names what is under the folder, its parts separated by '/'. */

#ifndef DOS_TEST_SCRATCH_H
#define DOS_TEST_SCRATCH_H

#include "dd.h"
#include "dd_test.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	DOS_SCRATCH_PATH_MAX = 2048
};

typedef struct dos_scratch
{
	char root[DOS_SCRATCH_PATH_MAX]; /* the folder, NUL-terminated */
	size_t len;
	char separator; /* the host's: '\' or '/' */
	bool made;
} dos_scratch;

/* Makes the folder, once the folders killed runs left are removed: false, with the test failed, when it cannot be made. */
bool dos_scratch_make(dd_test* t, dos_scratch* s);

/* Removes the folder and everything in it, read-only files included. */
void dos_scratch_remove(dos_scratch* s);

/* The host path of relative, NUL-terminated in storage; empty when it does not fit. An empty relative is the folder. */
dd_string dos_scratch_path(const dos_scratch* s, const char* relative, dd_slice_u8 storage);

/* Makes a folder, or a file holding text: false, with the test failed, when it cannot be made. */
bool dos_scratch_make_folder(dd_test* t, const dos_scratch* s, const char* relative);
bool dos_scratch_write(dd_test* t, const dos_scratch* s, const char* relative, const char* text);

bool dos_scratch_is_file(const dos_scratch* s, const char* relative);
bool dos_scratch_is_folder(const dos_scratch* s, const char* relative);
bool dos_scratch_exists(const dos_scratch* s, const char* relative);

/* The entries of the folder relative whose name is name ignoring case - more than one on a file system that keeps case
   apart - whose name is name exactly, and whose name starts with prefix. */
uint32_t dos_scratch_count_named(const dos_scratch* s, const char* relative, const char* name);
bool dos_scratch_has_spelling(const dos_scratch* s, const char* relative, const char* name);
uint32_t dos_scratch_count_prefixed(const dos_scratch* s, const char* relative, const char* prefix);

/* Moves the modified time of relative back by seconds. */
dd_status dos_scratch_age(const dos_scratch* s, const char* relative, int64_t seconds);

/* The bytes of the file relative, into out: as sys_file_read_all reads them. */
dd_status dos_scratch_read(const dos_scratch* s, const char* relative, dd_slice_u8 out, size_t* size);

#endif
