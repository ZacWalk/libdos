/* libdos by Zac Walker
 *
 * demu: what its parts share. main.c holds the entry, the debugger's commands and the helpers below; cc.c the
 * compiler's commands, and cc_ddc.c, fenced, their calls into ddc; runner.c the program runner, with LIB's stand-in in
 * lib-omf.c and the system's terminal in terminal_win.c or terminal_posix.c; boot.c boot mode. Every part takes its
 * memory from sys's heap, the allocator main hands it, and gives back what it took before it returns. */

#ifndef DEMU_H
#define DEMU_H

#include "dd.h"
#include "libdesktop/sys/console.h"
#include "libdos/folder-host.h"
#include "libdos/machine.h"

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* The longest host path demu builds, its NUL included. */
	DEMU_PATH_MAX = 4096,
	/* The scratch a machine keeps in its block; past it, the machine grows through demu's allocator. */
	DEMU_MACHINE_SCRATCH = 65536,
	/* The bytes the text screen takes at the most, its zero byte included. */
	DEMU_SCREEN_SIZE = 8192
};

/* NUL-terminated UTF-8 texts: the command line's arguments, or a list made of some of them. */
typedef struct demu_texts
{
	const char* const* p;
	size_t len;
} demu_texts;

/* The texts from first on: none when there are fewer. */
demu_texts demu_texts_from(demu_texts texts, size_t first);

/* ---- Output ------------------------------------------------------------------------------------------------- */

/* Writes text to standard output or standard error as it is, unbuffered, so that what demu says keeps its order with
   what a program writes. */
void demu_write(sys_stream stream, dd_string text);

/* Writes what snprintf made in buffer: made is snprintf's answer, and text that did not fit is cut to the buffer. */
void demu_print(sys_stream stream, dd_view_u8 buffer, int made);

/* A length as printf's precision takes one, for "%.*s". */
static inline int demu_width(size_t length)
{
	return length < (size_t)INT_MAX ? (int)length : INT_MAX;
}

/* A string's bytes as "%.*s" takes them: never null, even for an empty string. */
static inline const char* demu_chars(dd_string text)
{
	return text.p != NULL ? (const char*)text.p : "";
}

/* ---- Text --------------------------------------------------------------------------------------------------- */

/* An ASCII letter in upper case; anything else as it is. */
char demu_upper(char c);

/* Whether two names are the same, ignoring the case of ASCII letters as DOS ignores it. */
bool demu_same_text(const char* a, const char* b);

/* What C's atoi makes of text: white space skipped, a sign, then the digits up to the first that is not one; 0 for
   none, and the nearest value for a number past the range. */
int32_t demu_atoi(const char* text);

/* What C's strtoul makes of text in base 10: white space skipped, a sign, then digits, and *end where it stopped - text
   itself when there were no digits. A minus sign negates in unsigned arithmetic, and a number past the range is
   UINT64_MAX. */
uint64_t demu_strtou(const char* text, const char** end);

/* What C's atof makes of text: white space skipped, a sign, digits with a fraction, and an exponent; 0 for none. */
double demu_atof(const char* text);

/* ---- The host ----------------------------------------------------------------------------------------------- */

/* Whether the host writes paths as Windows does - a drive letter or a share first, '\' between the names, and names
   that do not differ by case - rather than as POSIX does. */
bool demu_windows_paths(void);

/* The whole of the file at path, in one block from alloc that dd_free(alloc, out->p, out->len) gives back: false, with
 *out untouched, for a file that is not there, a folder, an empty file, or one there is no memory for. */
bool demu_read_file(const char* path, const dd_allocator* alloc, dd_slice_u8* out);

/* bytes as the whole of the file at path, which is made, or emptied first: false when it cannot be written. */
bool demu_write_file(const char* path, dd_view_u8 bytes);

/* A machine in its power-on state - the 386, reporting DOS 5.00 - that keeps DEMU_MACHINE_SCRATCH bytes of its block
   for its own work and grows past them through alloc, which must outlive it: null when it cannot be made. Given back
   with dos_machine_destroy(m, alloc). */
dos_machine* demu_machine_create(const dd_allocator* alloc);

/* A folder host whose drive is the current folder, its listings and searches taking their memory from alloc, which must
   outlive it: null when it cannot be made. Given back with dos_folder_host_destroy(h, alloc). */
dos_folder_host* demu_folder_create(const dd_allocator* alloc);

/* ---- The commands ------------------------------------------------------------------------------------------- */

/* demu --info and -d: describes a DOS executable - its MZ header, or that it is a COM file. The exit code. */
uint8_t demu_show_info(const char* path, const dd_allocator* alloc);

/* demu [options] program [arguments] (runner.c): runs a DOS program to its end with its console on the host's standard
   streams; args are the options, the program and its arguments. The program's exit code, or 1 when it cannot run. */
uint8_t demu_run_dos_program(demu_texts args, const dd_allocator* alloc);

/* The runner's half of the usage text. */
void demu_runner_usage(void);

/* demu --boot (boot.c): boot mode, headless. Attaches disk images, powers on, and carries out the steps against the
   console; args are the command's own, after --boot. 0 when every step has happened, 1 when one did not, 2 when the
   machine stopped or could not start. */
uint8_t demu_run_boot(demu_texts args, const dd_allocator* alloc);

/* Its half of the usage text. */
void demu_boot_usage(void);

/* demu --cc and --ccbench (cc.c): args are the command's own, after its name; writes is --cc, which writes the program,
   rather than --ccbench, which runs it and reports what it cost. The exit code. */
uint8_t demu_cc_command(demu_texts args, bool writes, const dd_allocator* alloc);

/* ---- The compiler: cc.c, and cc_ddc.c, which calls ddc ------------------------------------------------------ */

typedef enum demu_cc_cpu
{
	DEMU_CC_8086 = 0,
	DEMU_CC_386 = 1
} demu_cc_cpu;

typedef enum demu_cc_format
{
	DEMU_CC_COM = 0, /* tiny model, loaded at 100h */
	DEMU_CC_EXE = 1  /* small-model MZ .EXE */
} demu_cc_format;

/* What --cc and --ccbench are asked to do. The texts are the command line's, and live as long as it does. */
typedef struct demu_cc_request
{
	demu_texts sources;
	demu_texts includes;
	demu_texts defines; /* NAME or NAME=VALUE, as -D spells them */
	const char* output; /* where --cc writes the program; null: beside the first source */
	demu_cc_cpu cpu;
	demu_cc_format format;
	int32_t optimisation; /* 0 to 3 */
	int32_t stack;        /* the stack above the program, in bytes; 0: ddc's own size */
	bool format_explicit;
	bool map; /* list each function kept, largest first */
} demu_cc_request;

/* Compiles the request's sources into one program with ddc, saying on stderr what ddc had to say and on stdout, with
   map, each function kept, then the program's size. The program is one block from alloc, *image, given back with
   dd_free(alloc, image->p, image->len): false, with *image untouched, when ddc refused the sources or no memory was
   left. */
bool demu_cc_compile(const demu_cc_request* request, const dd_allocator* alloc, dd_slice_u8* image);

#endif
