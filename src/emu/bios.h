#ifndef DOS_BIOS_H
#define DOS_BIOS_H

// libdos by Zac Walker
//
// PC BIOS services (INT 10h video, 11h/12h equipment, 13h disk, 15h system,
// 16h keyboard, 19h bootstrap, 1Ah clock) plus the INT 33h mouse driver, and
// the input state they read. The BIOS data area lives in emulated memory at
// segment 0x40 so programs that poke it directly - and most of them do - see
// the truth. The disks and the bootstrap serve boot mode only. Internal.

#include "dos-base.h"
#include "libdos/host.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DOS_BDA_SEGMENT = 0x0040,
	DOS_BDA_KEYBOARD_FLAGS = 0x0017,
	DOS_BDA_KEYBOARD_HEAD = 0x001a,
	DOS_BDA_KEYBOARD_TAIL = 0x001c,
	DOS_BDA_KEYBOARD_BUFFER = 0x001e,
	DOS_BDA_KEYBOARD_BUFFER_END = 0x003e,
	DOS_BDA_TIMER_TICKS = 0x006c
};

typedef struct dos_mouse_state
{
	bool present;             // power-on true
	int32_t visible;          // hide count, visible when >= 0; power-on -1
	int32_t x, y;             // in virtual mouse units (0-639, 0-199 scaled by mode)
	int32_t min_x, max_x;     // power-on 0 and 639
	int32_t min_y, max_y;     // power-on 0 and 199
	uint32_t buttons;         // bit 0 the left, 1 the right, 2 the middle
	int32_t delta_x, delta_y; // accumulated since the last read of AH=0Bh
	uint32_t press_count[3], release_count[3];
	int32_t press_x[3], press_y[3], release_x[3], release_y[3];
	uint16_t callback_mask;
	uint32_t callback;                    // segment:offset
	int32_t granularity_x, granularity_y; // power-on 8
} dos_mouse_state;

// A drive boot mode's INT 13h serves. The drive is the host's, attached to
// the machine; a reset keeps it. It is attached when it has a reader.
typedef struct dos_bios_drive
{
	dos_drive drive;
	dos_drive_geometry geometry;
	bool extensions; // the LBA calls, AH=41h-48h; hard disks only
	uint8_t status;  // the last call's, for AH=01h
} dos_bios_drive;

// Floppies 00h and 01h, then hard disks 80h and 81h.
enum
{
	DOS_BIOS_DRIVE_COUNT = 4
};

typedef struct dos_bios_state
{
	uint16_t equipment; // power-on 0021h
	uint16_t memory_kb; // power-on 640
	uint32_t ticks;
	dos_mouse_state mouse;

	// The host's, attached to the machine: a reset keeps them.
	dos_bios_drive drives[DOS_BIOS_DRIVE_COUNT];
	uint8_t boot_drive;
} dos_bios_state;

void dos_bios_reset(dos_machine* s);

// An IBM PC 5150's ROM for boot mode, on top of dos_bios_reset: the model byte
// and date, the diskette parameter table, an equipment word that counts the
// floppies, and nothing above INT 1Fh - DOS brings its own.
void dos_bios_reset_pc(dos_machine* s);

// The index into dos_bios_state::drives of a BIOS drive number, in *index: false for a number that is no drive's.
bool dos_bios_drive_index(uint8_t drive, size_t* index);

// What INT 19h does: loads the boot drive's first sector to 0000:7C00 and
// jumps to it with DL holding the drive. False, with the machine stopped, if
// there is nothing there to boot.
bool dos_bios_bootstrap(dos_machine* s);

// Services the BIOS interrupt vectors. Returns false if the vector is not ours.
bool dos_bios_interrupt(dos_machine* s, uint8_t vector);

// Pushes a key into the BIOS keyboard buffer. `scancode` is the XT make code,
// `ascii` the translated character (0 for extended keys).
void dos_bios_push_key(dos_machine* s, uint8_t scancode, uint8_t ascii);
bool dos_bios_peek_key(dos_machine* s, uint16_t* key);
bool dos_bios_pop_key(dos_machine* s, uint16_t* key);

// Translates a scancode arriving from the keyboard controller and files it in
// the BIOS buffer; this is what the INT 9 handler does.
void dos_bios_keyboard_interrupt(dos_machine* s);

// Rewinds the return address of the interrupt currently being serviced so the
// INT instruction runs again. Used by the calls that block on input.
void dos_bios_retry_interrupt(dos_machine* s);

#ifdef __cplusplus
}
#endif

#endif
