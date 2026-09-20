/* libdos by Zac Walker
 *
 * The emulator's calls through the host table's optional entries, each doing what the entry's comment in
 * libdos/host.h says when the host left it null. Internal. */

#ifndef DOS_HOST_CALLS_H
#define DOS_HOST_CALLS_H

#include "dos-base.h"
#include "libdos/host.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* file_copy, or a copy through file_open, file_create, file_read and file_write. */
dd_status dos_host_copy_file(const dos_host* h, dd_string from, dd_string to);
dd_status dos_host_truncate(const dos_host* h, uint32_t handle);
bool dos_host_console_write(const dos_host* h, uint16_t handle, dd_view_u8 data);
dd_status dos_host_console_read(const dos_host* h, dd_slice_u8 data, size_t* got);
/* Whether the host has taken the console over: a host is there, and its console_read of no bytes answers DD_OK. */
bool dos_host_console_owned(const dos_host* h);
bool dos_host_console_ready(const dos_host* h);
bool dos_host_console_is_device(const dos_host* h, uint16_t handle);
dd_status dos_host_run_native(const dos_host* h, dd_string name, dd_string tail, dd_string directory,
                              uint8_t* exit_code);
void dos_host_trace(const dos_host* h, dd_string text);
void dos_host_video_text(const dos_host* h, uint8_t character);

#ifdef __cplusplus
}
#endif

#endif
