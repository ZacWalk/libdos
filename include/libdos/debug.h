/* libdos by Zac Walker
 *
 * Looking at a machine: an 8086, 80186 and 80386 (16-bit forms) disassembler and a capture of the state a debugger
 * shows. Neither changes the machine: nothing here reads through a port, latches display memory or acknowledges an
 * interrupt, so a debugger can look at a running machine as often as it likes. */

#ifndef LIBDOS_DEBUG_H
#define LIBDOS_DEBUG_H

#include "dd.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

enum
{
	/* The bytes dos_debug_format writes at the most, its zero byte included. */
	DOS_DEBUG_TEXT_SIZE = 2048,
	/* The instructions a capture disassembles from CS:IP. */
	DOS_DEBUG_CODE_LINES = 8
};

/* One instruction. */
typedef struct dos_disassembly
{
	uint16_t length; /* its bytes, at least 1 */
	char bytes[32];  /* its first 15 bytes in hex, NUL-terminated */
	char text[64];   /* "mov ax,1234h", NUL-terminated */
} dos_disassembly;

/* The instruction at segment:offset in the machine's memory. */
dos_disassembly dos_disassemble(const dos_machine* m, uint16_t segment, uint16_t offset);

/* The processor's registers: a fixed record, what a debugger keeps of each instruction it follows. */
typedef struct dos_debug_registers
{
	uint16_t ax, bx, cx, dx, si, di, bp, sp;
	uint16_t cs, ds, es, ss, ip, flags;
} dos_debug_registers;

/* Fills *out with the processor's registers: the part of dos_debug_capture cheap enough to take at every step. */
void dos_debug_capture_registers(const dos_machine* m, dos_debug_registers* out);

/* What a debugger shows of a machine: a fixed record. */
typedef struct dos_debug_state
{
	uint64_t cycles;
	uint32_t dta; /* segment << 16 | offset */
	uint32_t timer_ticks;
	int32_t video_width;
	int32_t video_height;
	uint32_t open_files; /* files on the drive the program has open */
	uint16_t ax, bx, cx, dx, si, di, bp, sp;
	uint16_t cs, ds, es, ss, ip, flags;
	uint16_t psp_segment;
	uint16_t free_paragraphs;
	uint16_t largest_block;
	uint16_t timer_reload;
	uint8_t video_mode;
	bool adlib_active;
	dos_disassembly code[DOS_DEBUG_CODE_LINES]; /* from CS:IP on */
} dos_debug_state;

/* Fills *out with the machine's state. */
void dos_debug_capture(const dos_machine* m, dos_debug_state* out);

/* The state as text, lines each ended by '\n' and a zero byte after them, into out: *length is the text's length
   without the zero byte. DD_TOO_SMALL, with nothing written and *length the bytes it needs, the zero byte included, when
   out cannot hold it; DOS_DEBUG_TEXT_SIZE bytes always can. */
dd_status dos_debug_format(const dos_debug_state* state, dd_slice_u8 out, size_t* length);

#ifdef __cplusplus
}
#endif

#endif
