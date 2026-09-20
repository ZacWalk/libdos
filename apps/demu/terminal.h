/* libdos by Zac Walker
 *
 * The terminal demu's program runner gives a DOS program as its console: standard input, byte for byte, and whether
 * the standard streams are a terminal. terminal_win.c has the Windows console's; terminal_posix.c a POSIX terminal's,
 * which goes into raw mode once the program first reads it and is put back however demu ends. Fenced: those files
 * make the system's terminal calls. What the program writes goes out through sys's standard streams. */

#ifndef DEMU_TERMINAL_H
#define DEMU_TERMINAL_H

#include "dd.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Makes the standard streams the program's console, before it runs. */
void demu_terminal_open(void);

/* Puts the terminal back as it was before demu_terminal_open, however the run ended. */
void demu_terminal_close(void);

/* Reads up to data.len bytes of input into data: their count, 0 at its end. A terminal gives a line at a time, as the
   Windows console does: edited, echoed, and ending CR LF. */
size_t demu_terminal_read(dd_slice_u8 data);

/* Whether a read would have something now without waiting: a key pressed at a terminal, or bytes still to come from a
   file or a pipe. */
bool demu_terminal_ready(void);

/* Whether standard handle 0, 1 or 2 is a character device rather than a file or a pipe. */
bool demu_terminal_is_device(uint16_t handle);

#endif
