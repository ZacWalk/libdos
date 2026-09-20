#ifndef DOS_DOS_H
#define DOS_DOS_H

// libdos by Zac Walker
//
// The DOS personality: the MZ/COM loader, the PSP and MCB memory chain, and
// the INT 21h service layer. This is the "Wine" part of the emulator - there
// is no DOS kernel in memory, only a faithful implementation of the interface
// programs were written against. Internal.

#include "dos-base.h"
#include "libdos/host.h"
#include "cpu.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DOS_MAX_FILES = 64, // system file table entries, shared by every process
	DOS_MAX_SEARCHES = DOS_HOST_SEARCHES,
	DOS_MAX_NESTING = 8,
	DOS_HANDLES = 20, // the handle table a PSP carries at offset 18h
	// 32 KB of environment strings, and the one terminator a copy of them may need.
	DOS_ENVIRONMENT_MAX = 0x8001,
	// No entry of the system file table: what a closed slot of a handle table holds, as a PSP's does. An entry that is
	// one is its number, below DOS_MAX_FILES.
	DOS_NO_FILE = 0xff
};

// What a system file table entry refers to.
enum
{
	DOS_DEVICE_NONE = 0, // a file on the drive
	DOS_DEVICE_CON = 1,
	DOS_DEVICE_AUX = 2,
	DOS_DEVICE_PRN = 3,
	DOS_DEVICE_NUL = 4
};

// One entry of the system file table. A process reaches it through the handle
// table in its PSP, so a duplicated or an inherited handle shares the entry -
// and with it the file position - exactly as on DOS.
typedef struct dos_file
{
	uint32_t references;  // handles pointing here, in every process; 0 = free
	bool permanent;       // the standard devices are never released
	bool host_open;       // host_handle is a file the host has open
	uint32_t host_handle; // the host's handle, while host_open
	uint8_t device;       // DOS_DEVICE_*
	uint8_t mode;         // the open mode; bit 7 set means a child does not inherit it
	char path[128];
} dos_file;

typedef struct dos_search
{
	bool used;
	uint32_t host_search; // the host's search, while used
	uint32_t stamp;       // also kept in the DTA, so a search that was closed is not mistaken for its successor
	uint32_t last_used;   // when the program last stepped it: the longest idle makes way for a new one
} dos_search;

// What a parent process needs back when the program it started through
// INT 21h AH=4Bh terminates.
typedef struct dos_exec_frame
{
	dos_cpu_state cpu;
	uint16_t psp;
	uint32_t dta;
} dos_exec_frame;

// What an embedder decides about the DOS personality. dos_reset keeps it.
typedef struct dos_config
{
	// What INT 21h AH=30h reports. Power-on 5.0.
	uint8_t version_major;
	uint8_t version_minor;

	// The environment of a program the host starts, as NAME=VALUE strings each
	// ended by a NUL. Empty means the built-in default.
	char environment[4096];
	size_t environment_length;
} dos_config;

typedef struct dos_state
{
	uint16_t psp_segment;
	uint16_t environment_segment;
	uint16_t first_mcb;
	uint16_t load_segment;
	uint32_t dta;          // segment:offset, packed seg << 16 | offset
	uint8_t current_drive; // 0 = A:, power-on 2
	char cwd[3][64];       // per-drive current directory, "\GAMES\WL" with no trailing backslash
	uint8_t return_code;
	uint8_t return_type;
	bool terminated;
	bool ctrl_break;
	uint8_t verify;
	uint8_t switch_char; // power-on '/'

	// The INT 21h AH=0Ah read in progress, as DS:DX, which spans one call per key.
	bool line_input;
	uint32_t line_buffer;

	// The scancode an extended key still owes the next AH=01h/06h/07h/08h.
	bool extended_pending;
	uint8_t extended_scancode;

	dos_file files[DOS_MAX_FILES];
	dos_search searches[DOS_MAX_SEARCHES];
	uint32_t search_stamp; // counts find-firsts and find-nexts, so stamps never repeat

	char program_path[128];
	uint32_t entry_cs_ip;
	uint32_t entry_ss_sp;
	uint16_t image_segment;
	uint32_t image_bytes;

	dos_exec_frame exec_stack[DOS_MAX_NESTING];
	size_t exec_depth;

	dos_config config;

	// Where a new environment's strings are copied before its block is allocated, which may lie over the block they
	// were read from: a program can free its own and still start a child with it.
	uint8_t environment_work[DOS_ENVIRONMENT_MAX];
} dos_state;

void dos_reset(dos_machine* s);
void dos_close_host_resources(dos_machine* s);
dd_status dos_read_program_bytes(const dos_host* host, dd_arena* scratch, dd_string path, size_t size,
                                 dd_view_u8* image);

// Loads a DOS executable image (MZ or COM) and leaves the CPU at its entry
// point. `program_path` is the DOS path the program will see in its PSP
// environment; `command_line` is everything after the program name. On failure
// `error` says why.
bool dos_load_program(dos_machine* s, dd_view_u8 image, dd_string program_path, dd_string command_line,
                      dd_error* error);

// Services INT 20h, 21h, 27h, 28h and 2Fh. Returns false if the vector is not
// ours, so the caller can fall through to the default handler.
bool dos_interrupt(dos_machine* s, uint8_t vector);

// Path handling, shared with the host: turns whatever the program passed into
// a normalised "C:\DIR\NAME.EXT" with no relative components. Writes it
// NUL-terminated into out, cut to out's size, and returns what it wrote: empty
// for an out with no room.
dd_string dos_resolve_path(dos_machine* s, dd_string input, dd_slice_u8 out);

// The memory chain. dos_alloc takes the first free block of at least `paragraphs`, as INT 21h AH=48h does, and returns
// its segment, or 0 with *largest the largest free block. dos_free and dos_resize take a block by its segment, which must
// be one the chain holds; *largest is set when dos_resize finds the block, to its size or to the most it could grow to.
uint16_t dos_alloc(dos_machine* s, uint16_t paragraphs, uint16_t* largest);
bool dos_free(dos_machine* s, uint16_t segment);
bool dos_resize(dos_machine* s, uint16_t segment, uint16_t paragraphs, uint16_t* largest);

// The free paragraphs in the chain and its largest free block, as MEM and the debugger report them.
void dos_free_memory(const dos_machine* s, uint16_t* free_paragraphs, uint16_t* largest);

// Handle I/O as INT 21h AH=3Fh and AH=40h do it, through the current
// process's handle table, so a redirected handle reaches its file: the count
// transferred in *count, or false when the handle is not open or the host
// fails. A console read gives 0 when the input is not ready yet; the caller
// decides whether to wait.
bool dos_read_handle(dos_machine* s, uint16_t handle, dd_slice_u8 data, size_t* count);
bool dos_write_handle(dos_machine* s, uint16_t handle, dd_view_u8 data, size_t* count);

// The system file table entry a handle of the current process refers to, or DOS_NO_FILE.
uint8_t dos_handle_file(dos_machine* s, uint16_t handle);

// Opens (or creates, or opens for appending) a file - or a device such as NUL
// - as a system file table entry with no handle yet, in *file. DD_LIMIT when
// the table is full, else the host's answer when it cannot be opened.
dd_status dos_open_file(dos_machine* s, dd_string path, dos_open_access access, bool create, bool append,
                        uint8_t attributes, uint8_t* file);

// Follows a rename on the host in the system file table: an open file named
// from, or inside the directory from, is named by to from now on.
void dos_rename_open_files(dos_machine* s, dd_string from, dd_string to);

// Points a handle of the current process at a system file table entry and
// returns the one it pointed at before, or DOS_NO_FILE; `file` DOS_NO_FILE
// closes the handle. A handle past the table's end is left alone, and `file`
// is returned for the caller to release. Redirection is this, done before a
// command and undone after it.
uint8_t dos_point_handle(dos_machine* s, uint16_t handle, uint8_t file);

// Drops one reference to an entry, closing the file when none are left. DOS_NO_FILE is passed over.
void dos_release_file(dos_machine* s, uint8_t file);

// Starts `path` as a child of the program that is in INT 21h AH=4Bh, exactly
// as that call does: the CPU moves to the child, and the parent carries on
// after its INT when the child ends. `environment` is the block to copy for
// the child, 0 for the parent's own. A child's handles 0 and 1 can be pointed
// at other entries (DOS_NO_FILE inherits them). On failure returns false with
// the DOS error.
bool dos_start_child(dos_machine* s, dd_string path, dd_string tail, uint16_t environment, uint8_t input,
                     uint8_t output, uint8_t* error);

// The value of `name` in an environment block (0 for the current process's),
// copied whole into out and in *value; false if it is not set, or is longer
// than out.
bool dos_environment_value(dos_machine* s, uint16_t environment, dd_string name, dd_slice_u8 out, dd_string* value);

// The length of the NAME=VALUE string at offset in an environment block, read
// whole whatever its length; 0 for the empty string that ends the block.
uint32_t dos_environment_length(dos_machine* s, uint16_t environment, uint16_t offset);

#ifdef __cplusplus
}
#endif

#endif
