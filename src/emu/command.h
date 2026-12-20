#ifndef DOS_COMMAND_H
#define DOS_COMMAND_H

// libdos by Zac Walker
//
// COMMAND.COM, mapped rather than run: its built-in commands carried out
// natively. Two callers share them - the prompt dui comes up with, which
// writes to the emulated screen, and a program that EXECs COMMAND.COM /C,
// whose output goes through its own standard handles and so honours
// redirection.

#include "dos-base.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Where a built-in command's output goes. `error` marks a message for the
// standard error handle; `clear` is CLS, null where there is no screen to clear.
// `confirm` puts a yes-or-no question - DEL's, before it empties a directory -
// and says whether the answer was yes. The context is the caller's.
typedef struct dos_command_output
{
	void (*write)(dos_machine* s, dd_string text, bool error, void* context);
	void (*clear)(dos_machine* s, void* context);
	bool (*confirm)(dos_machine* s, dd_string question, void* context);
	void* context;
} dos_command_output;

// Splits a typed line into the command word and the rest. The word ends where
// DOS ends it, so "echo." is ECHO with "." and "cd\" is CD with "\". The word
// is copied into command, NUL-terminated and cut to its size, and its length
// returned; argument is the rest of the line, a view into it. `separated`, if
// non-null, reports whether white space stood between the word and the rest.
size_t dos_command_split(dd_string line, dd_slice_u8 command, dd_string* argument, bool* separated);

// Runs a built-in command. Returns false if `name` is not one, so the caller
// can look for a program instead; `exit_code` is the errorlevel it leaves.
bool dos_command_builtin(dos_machine* s, dd_string name, dd_string argument, const dos_command_output* out,
                         uint8_t* exit_code, bool separated);

typedef enum dos_command_result
{
	DOS_COMMAND_DONE,          // a built-in or a native program ran, and the return code is set
	DOS_COMMAND_STARTED,       // a program was started as a child of the caller
	DOS_COMMAND_FAILED,        // nothing could be done; `error` is the DOS error
	DOS_COMMAND_NOT_A_COMMAND, // no /C in the tail: the caller loads COMMAND.COM itself
} dos_command_result;

// INT 21h AH=4Bh of COMMAND.COM: carries out the /C command line in `tail`
// for the program that made the call. `environment` is the block it passed
// for COMMAND.COM, 0 for its own.
dos_command_result dos_command_exec(dos_machine* s, dd_string tail, uint16_t environment, uint8_t* error);

#ifdef __cplusplus
}
#endif

#endif
