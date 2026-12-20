/* libdos by Zac Walker
 *
 * The emulated PC: one instance, and the functions a host calls on it. A machine lives in one block of memory:
 * dos_machine_size says how big it is for a config, dos_machine_init makes one in a block the caller supplies and
 * dos_machine_create in one from the caller's allocator. Its guest memory - the megabyte of RAM and ROM, the display
 * adapter's planes and the picture it draws - is inside that block; program and disk images stay in the caller's memory,
 * read during the call that is given them. Nothing here knows what a file, a window or a thread is: what the machine
 * needs of the system comes through the tables in host.h.
 *
 * A machine is used by one thread at a time. The host table and drives it is given are the host's, and their ctx must
 * outlive it. */

#ifndef LIBDOS_MACHINE_H
#define LIBDOS_MACHINE_H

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
	/* The samples a second dos_machine_generate_audio makes. */
	DOS_SAMPLE_RATE = 44100,
	/* The largest picture a machine draws. */
	DOS_PICTURE_MAX_WIDTH = 720,
	DOS_PICTURE_MAX_HEIGHT = 480,
	/* The guest's memory: 1 MiB and the 64 KiB above it. The processor's addresses wrap at 1 MiB, as an 8086's do, so
	   only dos_machine_read_memory and dos_machine_write_memory reach the 64 KiB above. */
	DOS_ADDRESS_SPACE = 0x110000
};

typedef struct dos_machine dos_machine;

/* Which processor the program runs on. The default runs what late-80s programs assume: the 8086 and 80186, and the
   80386's two-byte opcodes in their 16-bit forms. The 8086 models stop the machine at anything an 8088 does not have and
   behave like one where it differs - PUSH SP and shift counts - and the strict one also refuses what a program on an XT
   without a coprocessor has no business executing: x87 escapes, WAIT, LOCK and HLT. */
typedef enum dos_cpu_model
{
	DOS_CPU_I386 = 0,
	DOS_CPU_I80186 = 1,
	DOS_CPU_I8086 = 2,
	DOS_CPU_I8086_STRICT = 3
} dos_cpu_model;

enum
{
	DOS_CPU_MODEL_COUNT = 4
};

/* What a machine is made with. */
typedef struct dos_machine_config
{
	dos_cpu_model model;   /* the processor; DOS_CPU_I386 is the default */
	uint8_t version_major; /* what INT 21h AH=30h reports */
	uint8_t version_minor;
	/* Bytes of the machine's block it keeps for its own work: a program image EXEC reads, the names a wildcard command
	   collects, COPY's buffer. 0: none. */
	size_t scratch_size;
	/* Where that work grows past scratch_size, a piece at a time, each given back before the call that took it
	   returns. Null: the machine works within scratch_size, and what does not fit fails as DOS fails for want of
	   memory. Read and kept: it must outlive the machine. */
	const dd_allocator* alloc;
} dos_machine_config;

/* The machine's keys: a key's value is its place in the keyboard's scancode table. */
typedef enum dos_machine_key
{
	// clang-format off
	DOS_KEY_NONE,
	DOS_KEY_ESCAPE, DOS_KEY_F1, DOS_KEY_F2, DOS_KEY_F3, DOS_KEY_F4, DOS_KEY_F5, DOS_KEY_F6, DOS_KEY_F7, DOS_KEY_F8,
	DOS_KEY_F9, DOS_KEY_F10, DOS_KEY_F11, DOS_KEY_F12,
	DOS_KEY_BACKTICK, DOS_KEY_NUM1, DOS_KEY_NUM2, DOS_KEY_NUM3, DOS_KEY_NUM4, DOS_KEY_NUM5, DOS_KEY_NUM6, DOS_KEY_NUM7,
	DOS_KEY_NUM8, DOS_KEY_NUM9, DOS_KEY_NUM0, DOS_KEY_MINUS, DOS_KEY_EQUALS, DOS_KEY_BACKSPACE,
	DOS_KEY_TAB, DOS_KEY_Q, DOS_KEY_W, DOS_KEY_E, DOS_KEY_R, DOS_KEY_T, DOS_KEY_Y, DOS_KEY_U, DOS_KEY_I, DOS_KEY_O,
	DOS_KEY_P, DOS_KEY_LEFT_BRACKET, DOS_KEY_RIGHT_BRACKET, DOS_KEY_BACKSLASH,
	DOS_KEY_CAPS_LOCK, DOS_KEY_A, DOS_KEY_S, DOS_KEY_D, DOS_KEY_F, DOS_KEY_G, DOS_KEY_H, DOS_KEY_J, DOS_KEY_K, DOS_KEY_L,
	DOS_KEY_SEMICOLON, DOS_KEY_QUOTE, DOS_KEY_ENTER,
	DOS_KEY_LEFT_SHIFT, DOS_KEY_Z, DOS_KEY_X, DOS_KEY_C, DOS_KEY_V, DOS_KEY_B, DOS_KEY_N, DOS_KEY_M, DOS_KEY_COMMA,
	DOS_KEY_PERIOD, DOS_KEY_SLASH, DOS_KEY_RIGHT_SHIFT,
	DOS_KEY_LEFT_CTRL, DOS_KEY_LEFT_ALT, DOS_KEY_SPACE, DOS_KEY_RIGHT_ALT, DOS_KEY_RIGHT_CTRL,
	DOS_KEY_INSERT, DOS_KEY_DEL, DOS_KEY_HOME, DOS_KEY_END, DOS_KEY_PAGE_UP, DOS_KEY_PAGE_DOWN, DOS_KEY_UP, DOS_KEY_DOWN,
	DOS_KEY_LEFT, DOS_KEY_RIGHT,
	DOS_KEY_NUM_LOCK, DOS_KEY_KEYPAD_SLASH, DOS_KEY_KEYPAD_STAR, DOS_KEY_KEYPAD_MINUS, DOS_KEY_KEYPAD_PLUS,
	DOS_KEY_KEYPAD_ENTER, DOS_KEY_KEYPAD_PERIOD,
	DOS_KEY_KEYPAD0, DOS_KEY_KEYPAD1, DOS_KEY_KEYPAD2, DOS_KEY_KEYPAD3, DOS_KEY_KEYPAD4, DOS_KEY_KEYPAD5, DOS_KEY_KEYPAD6,
	DOS_KEY_KEYPAD7, DOS_KEY_KEYPAD8, DOS_KEY_KEYPAD9,
	DOS_KEY_PRINT_SCREEN, DOS_KEY_SCROLL_LOCK, DOS_KEY_PAUSE
	// clang-format on
} dos_machine_key;

enum
{
	DOS_MACHINE_KEY_COUNT = 102
};

/* ---- The instance ------------------------------------------------------------------------------------------- */

/* The bytes a machine made with config takes, its scratch included. */
size_t dos_machine_size(const dos_machine_config* config);

/* Makes a machine in block, at least dos_machine_size(config) bytes, in its power-on state. The machine lives in the
   block, which must outlive it; nothing else is allocated. Call dos_machine_close before dropping the block.
   DD_TOO_SMALL when the block cannot hold it, with *out untouched. */
dd_status dos_machine_init(dd_slice_u8 block, const dos_machine_config* config, dos_machine** out);

/* Makes a machine in one block from alloc: DD_NO_MEMORY when the allocator refuses, with *out untouched. */
dd_status dos_machine_create(const dos_machine_config* config, const dd_allocator* alloc, dos_machine** out);

/* Closes open host files and searches and detaches the host and drives. Call before dropping an init machine's block
   or releasing its host context. Null is ignored; repeated closes are safe. */
void dos_machine_close(dos_machine* machine);

/* Closes and gives back a machine dos_machine_create made, to the allocator it came from. Null is ignored. */
void dos_machine_destroy(dos_machine* machine, const dd_allocator* alloc);

/* ---- Settings, which outlive dos_machine_reset ------------------------------------------------------------------ */

/* Closes and invalidates the old host's open files and searches, then copies the new table. Its ctx must stay live
   until the host is replaced or the machine is closed. A table with no file_open takes the host away. */
void dos_machine_set_host(dos_machine* m, const dos_host* host);

void dos_machine_set_cpu_model(dos_machine* m, dos_cpu_model model);
/* What INT 21h AH=30h reports. */
void dos_machine_set_dos_version(dos_machine* m, uint8_t major, uint8_t minor);
/* The environment a program the host starts is given, as NAME=VALUE strings, copied; none restores the default.
   DD_TOO_LARGE past the 4 KB it holds and DD_INVALID_ARGUMENT for an empty string, with the environment unchanged. */
dd_status dos_machine_set_environment(dos_machine* m, dd_view_string variables);
/* The emulated processor's clock, which sets dos_machine_cycles_per_frame and the speed of the timer: power-on 8 MHz. */
void dos_machine_set_cpu_hz(dos_machine* m, uint32_t hz);
uint32_t dos_machine_cpu_hz(const dos_machine* m);
/* A line for every interrupt the program calls, through the host's trace entry. */
void dos_machine_set_trace(dos_machine* m, bool trace);
/* Whether the picture is drawn while the machine runs; power-on true. */
void dos_machine_set_render_enabled(dos_machine* m, bool enabled);
/* Whether dos_machine_generate_audio makes sound; power-on false. */
void dos_machine_set_audio_enabled(dos_machine* m, bool enabled);

/* ---- Running ------------------------------------------------------------------------------------------------ */

/* Back to the power-on state, keeping the host, the drives and the settings above. */
void dos_machine_reset(dos_machine* m);

/* Makes a DOS path such as "C:\SRC" the current directory, if the host has it: DD_NOT_FOUND if not. */
dd_status dos_machine_set_current_directory(dos_machine* m, dd_string dos_path);

/* Resets the machine and loads an MZ or COM image, which is copied in and need only last the call, leaving the CPU at
   its entry point. dos_path is the path the program sees for itself, command_line all that follows its name. A failure
   leaves the machine exited, with the reason in *error (when it is not null) and in dos_machine_error. */
dd_status dos_machine_load_program(dos_machine* m, dd_view_u8 image, dd_string dos_path, dd_string command_line,
                                   dd_error* error);

/* Resets the machine to the built-in command interpreter's prompt, which is where the user lands with no program. */
void dos_machine_start_shell(dos_machine* m);
bool dos_machine_shell_active(const dos_machine* m);
/* Whether a program the shell started is running. */
bool dos_machine_program_running(const dos_machine* m);
/* The name of the program the shell is running, valid until the next call on the machine; empty when there is none. */
dd_string dos_machine_program_name(const dos_machine* m);

/* Runs a program by name, as typing it at the prompt would, so the prompt comes back when it ends: DD_NOT_FOUND when
   the host has no such program. A read or load failure reports its status, dos_machine_error and the screen. */
dd_status dos_machine_run_program(dos_machine* m, dd_string name, dd_string command_line);
/* Runs a program image the host read itself, which need only last the call, under the shell. A load failure reports
   its status, dos_machine_error and the screen. */
dd_status dos_machine_run_image(dos_machine* m, dd_view_u8 image, dd_string dos_path, dd_string command_line);

/* Boot mode: an IBM PC with no DOS mapped in, which loads a disk's boot sector and runs whatever it finds - DOS's own
   IO.SYS and MSDOS.SYS, on the emulated BIOS. Drives 00h and 01h are floppies, 80h and 81h hard disks. The table is
   copied, and its ctx must stay live until detached or the machine is closed. A table with no reader detaches the drive.
   extensions gives a hard disk
   INT 13h's LBA calls, AH=41h-48h. DD_INVALID_ARGUMENT for another number or a geometry INT 13h cannot describe.
   Attach the drives before dos_machine_power_on; a reset keeps them. */
dd_status dos_machine_attach_drive(dos_machine* m, uint8_t number, const dos_drive* drive, dos_drive_geometry geometry,
                                   bool extensions);
/* Starts the machine in boot mode from drive number, as its power switch would; a program jumping to FFFF:0000 does
   the same. DD_NOT_FOUND when there is nothing to boot there, with the machine stopped and the reason in *error (when it
   is not null) and in dos_machine_error. */
dd_status dos_machine_power_on(dos_machine* m, uint8_t number, dd_error* error);
/* The memory a booted machine has, 32 KB to 640 KB (the default), as on a 5150 with less: INT 12h reports it and
   nothing answers above it. Kept across dos_machine_power_on; DD_INVALID_ARGUMENT for a size out of range. */
dd_status dos_machine_set_memory_kb(dos_machine* m, uint32_t kb);

/* Runs until the budget of cycles is spent or the program ends, and draws the picture: the cycles it ran. */
uint64_t dos_machine_exec(dos_machine* m, uint64_t cycles);
/* A sixtieth of a second's cycles. */
uint32_t dos_machine_cycles_per_frame(const dos_machine* m);
/* The cycles run since the last reset. */
uint64_t dos_machine_cycles(const dos_machine* m);
/* Executes one instruction - a repetition of a string instruction is one - and moves the clock on by what it cost,
   drawing nothing: the cycles it took. A machine that has exited takes no step, and answers 0. This is how a debugger
   follows a program an instruction at a time. */
uint64_t dos_machine_step(dos_machine* m);
/* The instructions executed since the last reset, a repetition of a string instruction counting as one. */
uint64_t dos_machine_instructions(const dos_machine* m);

bool dos_machine_exited(const dos_machine* m);
uint8_t dos_machine_exit_code(const dos_machine* m);
/* Whether the emulator stopped the program rather than the program ending itself. */
bool dos_machine_faulted(const dos_machine* m);
/* Why the machine stopped or a program would not load; its status is DD_OK and its text empty when nothing went wrong.
   Valid as long as the machine is. */
const dd_error* dos_machine_error(const dos_machine* m);

/* ---- What it shows and plays -------------------------------------------------------------------------------- */

/* The picture as width x height words of 0x00RRGGBB, valid until the next dos_machine_exec. */
dd_view_u32 dos_machine_framebuffer(const dos_machine* m);
/* The same picture as dd.h's pixels, DD_PIXEL_BGRX8: the words' bytes on the little-endian machines libdos runs on. */
dd_image_view dos_machine_picture(const dos_machine* m);
int32_t dos_machine_width(const dos_machine* m);
int32_t dos_machine_height(const dos_machine* m);

/* What the display adapter is showing, for a host that draws text or a cursor of its own. */
typedef struct dos_video_info
{
	int32_t width; /* the picture, in pixels */
	int32_t height;
	uint32_t columns; /* the text grid, in a text mode */
	uint32_t rows;
	uint8_t mode;          /* the BIOS's video mode */
	uint8_t page;          /* the text page shown */
	uint8_t cursor_column; /* the shown page's cursor */
	uint8_t cursor_row;
	bool text;           /* a text mode, rather than graphics */
	bool cursor_visible; /* the CRTC shows the cursor */
} dos_video_info;

void dos_machine_video(const dos_machine* m, dos_video_info* out);

/* The text screen as ASCII lines, each ended by '\n', and a zero byte after them, into out: a character below a space
   or above '~' is shown as '.', and a NUL as a space. *length is the text's length, without the zero byte. DD_TOO_SMALL,
   with nothing written and *length the bytes it needs, the zero byte included, when out cannot hold it. */
dd_status dos_machine_text_screen(const dos_machine* m, dd_slice_u8 out, size_t* length);

/* Fills out with mono samples at DOS_SAMPLE_RATE covering the time since the previous call. */
void dos_machine_generate_audio(dos_machine* m, dd_slice_i16 out);

/* ---- Input -------------------------------------------------------------------------------------------------- */

void dos_machine_key_down(dos_machine* m, dos_machine_key key);
void dos_machine_key_up(dos_machine* m, dos_machine_key key);
/* Puts a key straight into the BIOS's keyboard buffer, as its INT 9 handler would: scancode is the XT make code, and
   character the character it gives, 0 for a key with none. A full buffer drops it. */
void dos_machine_push_key(dos_machine* m, uint8_t scancode, uint8_t character);
/* The mouse at a place on the picture, in its pixels. */
void dos_machine_mouse_move(dos_machine* m, int32_t x, int32_t y);
/* Button 0 is the left, 1 the right and 2 the middle. */
void dos_machine_mouse_button(dos_machine* m, uint32_t button, bool down);

/* Where the mouse driver has the mouse, in its own units, and the buttons held: bit 0 the left, 1 the right, 2 the
   middle. */
typedef struct dos_mouse_info
{
	int32_t x;
	int32_t y;
	uint32_t buttons;
	bool visible; /* the driver is drawing its pointer */
} dos_mouse_info;

void dos_machine_mouse(const dos_machine* m, dos_mouse_info* out);

/* ---- Guest memory ------------------------------------------------------------------------------------------- */

/* Copies out.len bytes of the guest's memory from address into out: RAM and ROM as the memory holds them, and in the
   display adapter's window, A0000h-BFFFFh, what lies under it rather than display memory. Nothing in the machine moves.
   DD_INVALID_ARGUMENT, with nothing written, for a range past DOS_ADDRESS_SPACE. */
dd_status dos_machine_read_memory(const dos_machine* m, uint32_t address, dd_slice_u8 out);
/* Copies data into the guest's memory at address, as dos_machine_read_memory reads it. */
dd_status dos_machine_write_memory(dos_machine* m, uint32_t address, dd_view_u8 data);

#ifdef __cplusplus
}
#endif

#endif
