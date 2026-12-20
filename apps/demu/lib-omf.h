/* libdos by Zac Walker
 *
 * The Microsoft OMF library manager demu runs in place of LIB.EXE, an OS/2 bound executable that cannot run emulated:
 * it makes a .LIB from .OBJ files and adds, replaces and removes modules, as LIB.EXE does. */

#ifndef DEMU_LIB_OMF_H
#define DEMU_LIB_OMF_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Where LIB's files are. map turns a name LIB was given into the host path to open, NUL-terminated in out with its
   length in *length, and answers false for a name it may not reach; a null map takes each name as a host path, relative
   to the host's current folder. */
typedef struct demu_lib_files
{
	bool (*map)(void* ctx, dd_string name, dd_slice_u8 out, size_t* length);
	void* ctx;
} demu_lib_files;

/* Carries out a LIB command tail - "MAPPER.LIB -+A.OBJ;" or "@MAPPER.LBR" - and returns LIB's exit code: 0 when the
   library was written and every file it names was read, 1 otherwise, having said why on stderr. verbose adds a line
   there for each library written. What it reads lives in an arena from alloc, given back before it returns. */
uint8_t demu_lib_run(dd_string args, const demu_lib_files* files, bool verbose, const dd_allocator* alloc);

#endif
