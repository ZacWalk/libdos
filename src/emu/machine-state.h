/* libdos by Zac Walker
 *
 * The machine as the emulator's own files see it: the whole PC as one plain-data struct in the machine's block, the
 * only path to its memory and ports, and the calls the parts make on each other. Internal: the public header,
 * libdos/machine.h, keeps dos_machine opaque. */

#ifndef DOS_MACHINE_STATE_H
#define DOS_MACHINE_STATE_H

#include "dos-base.h"
#include "libdos/host.h"
#include "libdos/machine.h"

#include "bios.h"
#include "chips.h"
#include "cpu.h"
#include "dos.h"
#include "shell.h"
#include "sound.h"
#include "vga.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	/* The guest's memory. dos_mem_read8 and dos_mem_write8 wrap every address at 1 MiB, as an 8086 does, so the
	   processor's accesses need no bounds test; the 64 KiB above is reached only through dos_machine_read_memory and
	   dos_machine_write_memory. */
	DOS_MEMORY_SIZE = DOS_ADDRESS_SPACE,
	/* Where the emulator keeps the interrupt stubs it owns. Every vector it services points into this page, so a program
	   can chain to the previous handler and still reach us. */
	DOS_CALLBACK_SEGMENT = 0xf000,
	DOS_CALLBACK_OFFSET = 0xe000,
	DOS_CALLBACK_OPCODE = 0xf1,
	/* The callback boot mode's reset vector makes: power the machine off and on. */
	DOS_CALLBACK_POWER_ON = 0xfe
};

struct dos_machine
{
	uint8_t memory[DOS_MEMORY_SIZE];
	dos_cpu_state cpu;
	dos_vga_state vga;
	dos_state dos;
	dos_bios_state bios;
	dos_pit_state pit;
	dos_pic_state pic;
	dos_keyboard_controller kbd;
	dos_sound_state sound;
	dos_shell_state shell;

	/* The host's table, held by value: a table with no file_open is no host. */
	dos_host host;

	/* The machine's own work: a fixed part in its block, growing through the config's allocator when there is one.
	   Every use restores it to the mark it started from before the call that made it returns. */
	dd_arena scratch;
	size_t block_size; /* the bytes dos_machine_create took, which dos_machine_destroy gives back */

	uint64_t cycles;
	uint32_t cpu_hz; /* power-on 8000000 */
	dos_cpu_model model;
	bool boot_mode;          /* no DOS mapped in: whatever was booted owns INT 20h and up */
	uint16_t boot_memory_kb; /* the RAM a booted machine has, from address 0; power-on 640 */
	uint32_t ram_end;        /* where RAM stops; nothing answers from there to A0000h */
	bool exited;
	uint8_t exit_code;
	bool faulted; /* stopped by the emulator, not by the program; error says why */
	bool trace;
	dd_error error; /* the reason the machine stopped, or why a program would not load */
};

static inline uint32_t dos_linear_address(uint16_t segment, uint16_t offset)
{
	return ((uint32_t)segment << 4) + offset;
}

/* Below ram_end is RAM. The A0000-BFFFF window belongs to the display adapter and everything from C0000 up is ROM, and
   a booted machine with less than 640 KB fitted has nothing in between: reads find FFh and writes are lost. These two
   functions are the only path to memory. */
static inline uint8_t dos_mem_read8(dos_machine* s, uint32_t address)
{
	address &= 0xfffff;
	if (address >= s->ram_end)
	{
		if (address >= 0xa0000 && address < 0xc0000)
		{
			return dos_vga_mem_read(s, address);
		}
		if (address < 0xa0000)
		{
			return 0xff;
		}
	}
	return s->memory[address];
}

static inline void dos_mem_write8(dos_machine* s, uint32_t address, uint8_t value)
{
	address &= 0xfffff;
	if (address >= s->ram_end)
	{
		if (address >= 0xa0000 && address < 0xc0000)
		{
			dos_vga_mem_write(s, address, value);
		}
		return;
	}
	s->memory[address] = value;
}

static inline uint16_t dos_mem_read16(dos_machine* s, uint32_t address)
{
	return (uint16_t)((uint32_t)dos_mem_read8(s, address) | ((uint32_t)dos_mem_read8(s, address + 1) << 8));
}

static inline void dos_mem_write16(dos_machine* s, uint32_t address, uint16_t value)
{
	dos_mem_write8(s, address, (uint8_t)value);
	dos_mem_write8(s, address + 1, (uint8_t)(value >> 8));
}

static inline uint8_t dos_read8(dos_machine* s, uint16_t segment, uint16_t offset)
{
	return dos_mem_read8(s, dos_linear_address(segment, offset));
}

static inline uint16_t dos_read16(dos_machine* s, uint16_t segment, uint16_t offset)
{
	return dos_mem_read16(s, dos_linear_address(segment, offset));
}

static inline void dos_write8(dos_machine* s, uint16_t segment, uint16_t offset, uint8_t value)
{
	dos_mem_write8(s, dos_linear_address(segment, offset), value);
}

static inline void dos_write16(dos_machine* s, uint16_t segment, uint16_t offset, uint16_t value)
{
	dos_mem_write16(s, dos_linear_address(segment, offset), value);
}

uint8_t dos_io_read8(dos_machine* s, uint16_t port);
void dos_io_write8(dos_machine* s, uint16_t port, uint8_t value);

/* Called by the CPU when it meets the callback opcode inside one of our stubs. */
void dos_machine_callback(dos_machine* s, uint8_t index);

/* Stops the machine because of something the program cannot be allowed to do or the emulator cannot do for it, keeping
   the first reason given and its status. */
void dos_machine_fault(dos_machine* s, dd_status status, dd_string reason);

/* Points vector n at the stub the emulator owns for it. */
void dos_machine_install_vector(dos_machine* s, uint8_t vector);
uint32_t dos_machine_stub_address(uint8_t vector);

/* Copies a NUL- or terminator-ended string out of emulated memory into out, NUL-terminated and cut to its size: what
   it copied, in out. */
dd_string dos_read_string(dos_machine* s, uint16_t segment, uint16_t offset, dd_slice_u8 out, uint8_t terminator);

/* Where the machine's own work takes its memory: take a mark before, and restore it before returning. */
static inline dd_arena* dos_machine_scratch(dos_machine* s)
{
	return &s->scratch;
}

#ifdef __cplusplus
}
#endif

#endif
