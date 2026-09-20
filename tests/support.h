/* libdos by Zac Walker
 *
 * What libdos's tests share: machines made from the test's tally, code loaded at 2000:0000 and stepped, the text
 * screen as a string, and the DOS programs ddc built for the tests, read from the --data folder. A test that reaches
 * into a machine includes machine-state.h, the emulator's own view of it. */

#ifndef DOS_TEST_SUPPORT_H
#define DOS_TEST_SUPPORT_H

#include "dd.h"
#include "dd_test.h"
#include "libdos/host.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* The scratch a test's machine keeps in its block; past it, the machine grows through the test's tally. */
	DOS_TEST_SCRATCH = 65536,
	/* The bytes the text screen takes at the most, its zero byte included. */
	DOS_TEST_SCREEN_SIZE = 8192
};

/* The processor a DOS program was compiled for, which names its fixture and the model it runs on. */
typedef enum dos_test_cpu
{
	DOS_TEST_8086 = 0,
	DOS_TEST_386 = 1
} dos_test_cpu;

/* text, which must be NUL-terminated, as a string. */
dd_string dos_test_str(const char* text);

/* A machine in its power-on state - the 386, reporting DOS 5.0 - made from the test's tally; null, with the test
   failed, when it cannot be made. */
dos_machine* dos_test_machine(dd_test* t);

/* Gives back a machine dos_test_machine made. Null is ignored. */
void dos_test_machine_free(dd_test* t, dos_machine* m);

/* The text screen, in storage of the support's own, valid until the next call; empty, with the test failed, when it
   does not fit. */
dd_string dos_test_screen(dd_test* t, const dos_machine* m);

/* Whether text holds needle. */
bool dos_test_contains(dd_string text, const char* needle);

/* How many times text holds needle, the matches not overlapping. */
size_t dos_test_count(dd_string text, const char* needle);

/* Whether text holds exactly bytes, a NUL among them compared as any other byte. */
bool dos_test_same(dd_string text, dd_view_u8 bytes);

/* Runs frames frames of the machine's clock, whatever it does. */
void dos_test_frames(dos_machine* m, uint32_t frames);

/* Runs up to frames frames of the machine's clock, stopping once it exits. */
void dos_test_frames_until_exit(dos_machine* m, uint32_t frames);

/* Puts each character of text straight into the BIOS's keyboard buffer, with no scancode. */
void dos_test_type(dos_machine* m, const char* text);

/* Presses and lets go of key, then runs frames frames. */
void dos_test_press(dos_machine* m, dos_machine_key key, uint32_t frames);

/* Copies code to 2000:0000 and points the CPU at it, with the data and extra segments there too and the stack at
   3000:FFFE. */
void dos_test_load_code(dos_machine* m, dd_view_u8 code);

/* Executes count instructions, each repetition of a string instruction counting as one. */
void dos_test_step(dos_machine* m, uint32_t count);

/* A DOS program ddc built for the tests, by its file name, from the --data folder: empty, with the test failed, when
   it is not there. Valid until the test ends. */
dd_view_u8 dos_test_program(dd_test* t, const char* name);

/* The program built from tests/dos/<name>.c for cpu: "<name>-8086.com" or "<name>-386.com". */
dd_view_u8 dos_test_program_for(dd_test* t, const char* name, dos_test_cpu cpu);

/* The processor model a program compiled for cpu runs on: the 8086's code on the strict 8086, which stops at anything
   an 8088 does not have. */
dos_cpu_model dos_test_model(dos_test_cpu cpu);

/* The name a check gives cpu: "8086" or "386". */
const char* dos_test_cpu_name(dos_test_cpu cpu);

/* What a program left when it ran. */
typedef struct dos_test_outcome
{
	bool loaded;
	bool exited;
	uint8_t exit_code;
	dd_string screen; /* the text screen, valid until the next dos_test_screen */
} dos_test_outcome;

/* Runs image as C:\TEST.COM on model with host (null: none) until it exits or 400 frames pass, on a machine of its
   own. */
dos_test_outcome dos_test_run(dd_test* t, dd_view_u8 image, dos_cpu_model model, const dos_host* host);

/* Gives m its host, loads image as C:\TEST.COM and runs it until it exits or 2000 frames pass: false when it would not
   load. */
bool dos_test_run_on(dos_machine* m, dd_view_u8 image, const dos_host* host);

#endif
