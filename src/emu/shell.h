#ifndef DOS_SHELL_H
#define DOS_SHELL_H

// libdos by Zac Walker
//
// A minimal command interpreter. It is not a DOS program - there is nowhere to
// load one from before a drive is mounted - but it uses the same DOS services
// a program would, so what it lists is exactly what a program will see.

#include "dos-base.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct dos_shell_state
{
	bool active; // the shell owns the screen and keyboard
	bool program_running;
	char line[128];
	size_t length;    // of the line typed so far, which leaves room for its NUL
	char program[64]; // name of the program that is running, for the host
	// A command's question - DEL's "Are you sure" - waits for the next line
	// typed; a yes runs `asked` again with `answered` set.
	bool asking;
	bool answered;
	char asked[128];
} dos_shell_state;

// Clears the screen, prints the banner and shows a prompt.
void dos_shell_start(dos_machine* s);

// Consumes whatever is in the keyboard buffer. Called once per frame while the
// shell is idle.
void dos_shell_tick(dos_machine* s);

// Loads and starts a program, as typing its name would. A program that is found
// but will not load is reported on the screen, and the shell stays at its
// prompt without showing it again; that is left to the caller.
dd_status dos_shell_run(dos_machine* s, dd_string dos_path, dd_string command_line);

// Loads and starts a program image already read by the host, returning to the
// shell prompt when it ends.
dd_status dos_shell_run_image(dos_machine* s, dd_view_u8 image, dd_string dos_path, dd_string command_line);

// Called when the program the shell started has terminated.
void dos_shell_program_finished(dos_machine* s);

// Shows the prompt for the current directory.
void dos_shell_prompt(dos_machine* s);

#ifdef __cplusplus
}
#endif

#endif
