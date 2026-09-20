/* libdos by Zac Walker
 *
 * What the emulator needs of the machine it runs on, as tables of functions a host fills: dos_host for the drive, the
 * clock and the console, and dos_drive for a disk boot mode's BIOS reads. The library never opens a file, reads a clock
 * or touches a terminal; a host decides what the emulated C: drive is, and where a disk's sectors live.
 *
 * A table is copied into the machine. Its ctx is the host's own object: it is passed to every function, including
 * cleanup, and must remain valid until the table is detached or the machine is closed. Paths are normalised DOS paths
 * such as "C:\GAME\DATA.BIN", in upper case, as dd_string: not NUL-terminated, and valid only during the call.
 *
 * The functions a table holds are called on the thread that runs the machine; one written in C++ must not throw. */

#ifndef LIBDOS_HOST_H
#define LIBDOS_HOST_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	/* The bytes of a disk's sector. */
	DOS_SECTOR_SIZE = 512,
	/* The directory searches a host keeps open at once, at the least: the emulator never holds more. */
	DOS_HOST_SEARCHES = 16,
	/* The bytes of a dos_file_info's name: 8.3 and its terminator. */
	DOS_FILE_NAME_SIZE = 13
};

/* What an open asks for: INT 21h AH=3Dh's AL, bits 0 and 1. */
typedef enum dos_open_access
{
	DOS_OPEN_READ = 0,
	DOS_OPEN_WRITE = 1,
	DOS_OPEN_READ_WRITE = 2
} dos_open_access;

/* Where a seek counts from: INT 21h AH=42h's AL. */
typedef enum dos_seek_origin
{
	DOS_SEEK_START = 0,
	DOS_SEEK_CURRENT = 1,
	DOS_SEEK_END = 2
} dos_seek_origin;

/* A file or directory as DOS sees it. */
typedef struct dos_file_info
{
	uint32_t size;
	uint16_t dos_date;  /* packed: yyyyyyym mmmddddd, the year from 1980 */
	uint16_t dos_time;  /* packed: hhhhhmmm mmmsssss, the seconds halved */
	uint8_t attributes; /* read-only 01h, hidden 02h, system 04h, directory 10h, archive 20h */
	bool directory;
	char name[DOS_FILE_NAME_SIZE]; /* 8.3, upper case, no path, NUL-terminated */
} dos_file_info;

/* The local wall clock, split the way INT 21h AH=2Ah and AH=2Ch hand it over. */
typedef struct dos_wall_time
{
	uint16_t year;      /* 1980 to 2099 */
	uint8_t month;      /* 1 to 12 */
	uint8_t day;        /* 1 to 31 */
	uint8_t weekday;    /* 0 for Sunday to 6 */
	uint8_t hour;       /* 0 to 23 */
	uint8_t minute;     /* 0 to 59 */
	uint8_t second;     /* 0 to 59 */
	uint8_t hundredths; /* 0 to 99 */
} dos_wall_time;

/* The drive, the clock and the console. Required entries must be filled whenever a table is given to a machine; an
   OPTIONAL one may be null, and the emulator then does what its comment says. A handle or a search is the host's own
   number for what it has open. A failure is any status but DD_OK: the emulator answers the program as DOS answers the
   call that failed, whichever status it was. */
typedef struct dos_host
{
	void* ctx;

	/* Opens a file that is there, for the access asked: its handle in *handle. */
	dd_status (*file_open)(void* ctx, dd_string path, dos_open_access access, uint32_t* handle);
	/* Makes an empty file in place of any there, with DOS's attribute bits: its handle in *handle, open to read and
	   write. */
	dd_status (*file_create)(void* ctx, dd_string path, uint8_t attributes, uint32_t* handle);
	/* Closes a handle from file_open or file_create. */
	void (*file_close)(void* ctx, uint32_t handle);
	/* Reads up to buffer.len bytes at the handle's position, which moves past them: the count in *got, 0 at the end. */
	dd_status (*file_read)(void* ctx, uint32_t handle, dd_slice_u8 buffer, size_t* got);
	/* Writes data at the handle's position, which moves past it: the count written in *put. */
	dd_status (*file_write)(void* ctx, uint32_t handle, dd_view_u8 data, size_t* put);
	/* Moves the handle's position by offset from origin: the new position, which DOS holds in 31 bits, in *position. */
	dd_status (*file_seek)(void* ctx, uint32_t handle, int32_t offset, dos_seek_origin origin, uint32_t* position);
	/* OPTIONAL. Sets the file's length to the handle's position. Null: the file is left as it is. */
	dd_status (*file_truncate)(void* ctx, uint32_t handle);
	/* Deletes a file that is there. */
	dd_status (*file_delete)(void* ctx, dd_string path);
	/* Renames a file or directory; a failure when from is not there or to is. */
	dd_status (*file_rename)(void* ctx, dd_string from, dd_string to);
	/* OPTIONAL. Copies a file, keeping its date. Null: the emulator copies it through file_open, file_read and
	   file_write. */
	dd_status (*file_copy)(void* ctx, dd_string from, dd_string to);
	/* Describes a file or directory that is there, into *info. */
	dd_status (*file_info)(void* ctx, dd_string path, dos_file_info* info);
	/* Sets a file's attributes: read-only 01h, hidden 02h, system 04h, archive 20h. */
	dd_status (*file_set_attributes)(void* ctx, dd_string path, uint8_t attributes);

	/* Starts a search of pattern, a path whose last part may hold DOS's wildcards, for the files and - with attribute
	   10h - the directories it matches: the search in *search and its first entry in *info. A host keeps at least
	   DOS_HOST_SEARCHES open at once. */
	dd_status (*find_first)(void* ctx, dd_string pattern, uint8_t attributes, uint32_t* search, dos_file_info* info);
	/* The search's next entry, into *info; DD_NOT_FOUND at the end, which may close the search. */
	dd_status (*find_next)(void* ctx, uint32_t search, dos_file_info* info);
	/* Ends a search; one the host has closed already is passed over. */
	void (*find_close)(void* ctx, uint32_t search);

	dd_status (*make_directory)(void* ctx, dd_string path);
	dd_status (*remove_directory)(void* ctx, dd_string path);
	bool (*directory_exists)(void* ctx, dd_string path);
	/* The bytes free on the drive. */
	uint32_t (*free_space)(void* ctx);
	/* The local wall clock, into *now. */
	void (*clock)(void* ctx, dos_wall_time* now);

	/* OPTIONAL. The DOS console. Takes what the program wrote to handle 1 or 2 (2 for its errors) and answers true, or
	   answers false to leave it for the emulated screen. Null: false. */
	bool (*console_write)(void* ctx, uint16_t handle, dd_view_u8 data);
	/* OPTIONAL. Reads up to data.len bytes of the console's input: the count in *got, 0 at the end of the input.
	   DD_UNSUPPORTED leaves the input to the emulated keyboard; a read of no bytes asks only whether the host has the
	   console, DD_OK if it has. Null: DD_UNSUPPORTED. */
	dd_status (*console_read)(void* ctx, dd_slice_u8 data, size_t* got);
	/* OPTIONAL. Whether console_read would give a character now, without waiting; never at the end of the input.
	   Null: false. */
	bool (*console_ready)(void* ctx);
	/* OPTIONAL. Whether handle 0, 1 or 2 is a character device (AX=4400h) rather than a redirected file. Null: true. */
	bool (*console_is_device)(void* ctx, uint16_t handle);
	/* OPTIONAL. Runs a program the host supplies itself instead of loading it, asked on every EXEC: name is the base
	   name in upper case with no extension, tail the command tail and directory the DOS current directory, such as
	   "C:\SRC". Its exit code in *exit_code; DD_NOT_FOUND when the host has no such program. Null: DD_NOT_FOUND. */
	dd_status (*run_native)(void* ctx, dd_string name, dd_string tail, dd_string directory, uint8_t* exit_code);
	/* OPTIONAL. A diagnostic line, for the host to show or drop. Null: nothing. */
	void (*trace)(void* ctx, dd_string text);
	/* OPTIONAL. Every character a program writes through INT 10h's teletype, character and string calls, in order.
	   Null: nothing. */
	void (*video_text)(void* ctx, uint8_t character);
} dos_host;

/* A table with no file_open is no host: a machine given one has no drive, and the calls that need one fail. */
static inline bool dos_host_present(const dos_host* h)
{
	return h->file_open != NULL;
}

/* A disk for boot mode's BIOS: an image read and written by position wherever the host keeps it - a file, memory. Its
   sectors are the reader's size in whole sectors of DOS_SECTOR_SIZE bytes. A writer with no write_at refuses every
   write, which the BIOS reports as a write fault. Both tables' ctx must remain valid until detached or closed. */
typedef struct dos_drive
{
	dd_file_reader reader;
	dd_file_writer writer;
} dos_drive;

/* A drive with no reader is none. */
static inline bool dos_drive_present(const dos_drive* d)
{
	return d->reader.size != NULL && d->reader.read_at != NULL;
}

/* How INT 13h's CHS calls see a drive. */
typedef struct dos_drive_geometry
{
	uint32_t cylinders;
	uint32_t heads;
	uint32_t sectors_per_track;
} dos_drive_geometry;

#ifdef __cplusplus
}
#endif

#endif
