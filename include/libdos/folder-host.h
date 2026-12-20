/* libdos by Zac Walker
 *
 * dos_host over one folder: a directory of the host's own, presented to the emulated program as its whole drive. An
 * application builds on the folder's table: it copies it, replaces the entries it overrides (the console, the clock,
 * the native programs, the traces) and calls the folder's own entries for the rest. The folder host reaches the system
 * through libdesktop's sys layer, in its own target, and this header names no operating system type and nothing of
 * sys's, so including it pulls nothing across the GUI boundary. */

#ifndef LIBDOS_FOLDER_HOST_H
#define LIBDOS_FOLDER_HOST_H

#include "dd.h"
#include "libdos/host.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	/* The longest host path the folder host takes, in bytes with its NUL: the drive's folder and what lies under it. */
	DOS_FOLDER_PATH_MAX = 4096
};

/* A folder host: one block, as a machine is. Its table's ctx is the host, which must outlive every machine it is given
   to. Used by one thread at a time. */
typedef struct dos_folder_host dos_folder_host;

/* Where a verbose line goes: the owner the application gave the host, and the line, valid during the call. The host
   never prints. */
typedef void dos_folder_log_fn(void* owner, dd_string line);

typedef struct dos_folder_host_config
{
	/* Where a folder's listing and an open search take their memory, a piece at a time, each given back when the
	   listing or the search ends. Read and kept: it must outlive the host. */
	const dd_allocator* alloc;
} dos_folder_host_config;

/* The bytes a folder host takes, for dos_folder_host_init. */
size_t dos_folder_host_size(void);

/* Makes a host in block, which must hold dos_folder_host_size() bytes; its drive is the current folder. The owner of a
   host made this way closes it with dos_folder_host_close before dropping the block. DD_TOO_SMALL for too small a
   block; a failure to find the current folder is sys's, with its words in *error when error is not null. */
dd_status dos_folder_host_init(dd_slice_u8 block, const dos_folder_host_config* config, dos_folder_host** out,
                               dd_error* error);

/* Makes a host in one block from alloc, as dos_machine_create does. */
dd_status dos_folder_host_create(const dos_folder_host_config* config, const dd_allocator* alloc, dos_folder_host** out,
                                 dd_error* error);

/* Closes the host's open files and ends its searches. Always called before a host made by init is dropped. */
void dos_folder_host_close(dos_folder_host* h);

/* Closes and gives back a host made by dos_folder_host_create, to the allocator it came from. Null is ignored. */
void dos_folder_host_destroy(dos_folder_host* h, const dd_allocator* alloc);

/* The table the folder is presented through, with the host as its ctx. */
dos_host dos_folder_host_table(dos_folder_host* h);

/* Mounts the host's folder (relative to the host's current directory if not absolute). An explicitly selected link
   to a directory is allowed as the root; guest paths do not follow links below it. This is not a security sandbox.
   DD_NOT_FOUND when nothing is there, DD_NOT_DIRECTORY for a file, DD_TOO_LARGE for a path past DOS_FOLDER_PATH_MAX;
   the drive is left as it was. */
dd_status dos_folder_host_set_root(dos_folder_host* h, dd_string directory);

/* The drive's folder on the host, NUL-terminated after its text; valid until the next set_root. */
dd_string dos_folder_host_root(const dos_folder_host* h);

/* The host's path for a DOS path, NUL-terminated in out, and its length in *length: the file the name reaches, whatever
   its case or by its alias, and a last component that is not there spelt as given. DD_TOO_SMALL, with nothing written
   and *length the bytes it needs, its NUL included, when out cannot hold it; DD_INVALID_ARGUMENT for a path that would
   climb above the drive or one too long for the host; DD_ACCESS_DENIED for a link or special entry; and for a folder
   on the way that will not list, why: DD_NO_MEMORY when the host's allocator refuses. */
dd_status dos_folder_host_to_host_path(const dos_folder_host* h, dd_string dos_path, dd_slice_u8 out, size_t* length);

/* Verbose: each file the program opens or creates is logged, and so is each trace line. */
void dos_folder_host_set_verbose(dos_folder_host* h, bool verbose);
/* The application's object, which the log receives and the application's own table entries reach through
   dos_folder_host_owner. The host keeps the pointer and never reads through it. */
void dos_folder_host_set_owner(dos_folder_host* h, void* owner);
void* dos_folder_host_owner(const dos_folder_host* h);
/* Where verbose lines go. Null: nowhere. */
void dos_folder_host_set_log(dos_folder_host* h, dos_folder_log_fn* log);

/* The local wall clock, as the folder's table gives it, for an entry that adds to it. */
void dos_folder_host_clock(dos_folder_host* h, dos_wall_time* now);

#ifdef __cplusplus
}
#endif

#endif
