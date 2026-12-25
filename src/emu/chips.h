#ifndef DOS_CHIPS_H
#define DOS_CHIPS_H

// libdos by Zac Walker
//
// The support chips a DOS program can see: the 8253 timer, the 8259 interrupt
// controllers and the 8042 keyboard controller. Only the behaviour programs
// actually depend on is modelled - counting, interrupt priority and the status
// bits that timing loops poll.

#include "dos-base.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	DOS_PIT_FREQUENCY = 1193182
};

typedef struct dos_pit_channel
{
	uint16_t reload; // power-on 0ffffh
	uint16_t latched;
	uint8_t mode;    // power-on 3
	uint8_t access;  // 1 = lo, 2 = hi, 3 = lo/hi; power-on 3
	bool write_high; // next lo/hi byte is the high one
	bool read_high;
	bool latch_pending;
	bool bcd;
	bool gate;  // power-on true
	bool armed; // modes 0 and 1 signal their terminal count once per count written; false once they have
	uint64_t start_tick;
	uint32_t counter; // power-on 10000h: a zero reload means a full 65536 ticks
} dos_pit_channel;

typedef struct dos_pit_state
{
	dos_pit_channel channel[3];
	uint64_t ticks;     // in 1.193182 MHz units
	uint64_t remainder; // cycles not yet converted to ticks

	// Cycles the CPU has run that the counters have not been moved on by, and
	// how many can pass before channel 0 next reaches zero. The counters are
	// only worked out then, or when a program looks at the timer.
	uint64_t pending;
	uint64_t due;
} dos_pit_state;

typedef struct dos_pic_chip
{
	uint8_t irr, imr, isr; // imr power-on 0ffh
	uint8_t base;          // power-on 8
	uint8_t init_step;     // the initialisation word expected next, 1 to 3; 0 once initialised
	bool auto_eoi;
	bool read_isr;
} dos_pic_chip;

typedef struct dos_pic_state
{
	dos_pic_chip master;
	dos_pic_chip slave;
} dos_pic_state;

typedef struct dos_keyboard_controller
{
	uint8_t output;
	uint8_t status; // power-on 14h
	uint8_t command;
	bool command_pending;
	uint8_t port_61;
	uint8_t queue[32];
	size_t queue_count;
} dos_keyboard_controller;

void dos_pit_reset(dos_pit_state* p);
void dos_pit_step(dos_machine* s, uint64_t cycles);

// Brings the counters up to date with the cycles run since they were last
// moved on, and works out when channel 0 is next due. The emulation loop adds
// each instruction's cycles to `pending` and calls this once they reach `due`,
// which raises IRQ 0 on exactly the instruction stepping every time would.
void dos_pit_sync(dos_machine* s);

uint8_t dos_pit_read(dos_machine* s, uint16_t port);
void dos_pit_write(dos_machine* s, uint16_t port, uint8_t value);

void dos_pic_reset(dos_pic_state* p);
// Raises and lowers an interrupt request line, 0 to 15: 8 and above are the slave's.
void dos_pic_raise(dos_machine* s, uint32_t irq);
void dos_pic_lower(dos_machine* s, uint32_t irq);
// The vector of the request the controllers would deliver now, in *vector: false when nothing is ready.
bool dos_pic_pending_vector(dos_machine* s, uint8_t* vector);
void dos_pic_acknowledge(dos_machine* s, uint8_t vector);
uint8_t dos_pic_read(dos_machine* s, uint16_t port);
void dos_pic_write(dos_machine* s, uint16_t port, uint8_t value);

void dos_kbd_push_scancode(dos_machine* s, uint8_t code);
uint8_t dos_kbd_read(dos_machine* s, uint16_t port);
void dos_kbd_write(dos_machine* s, uint16_t port, uint8_t value);

#ifdef __cplusplus
}
#endif

#endif
