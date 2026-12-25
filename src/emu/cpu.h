#ifndef DOS_CPU_H
#define DOS_CPU_H

// libdos by Zac Walker
//
// 8086/80186 real-mode CPU state and interpreter. The CPU is a plain-data
// struct so the whole machine can be copied, saved or inspected; every entry
// point takes the machine it belongs to. Internal.

#include "dos-base.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

// Register file order matches the x86 encoding, so a modrm field is a direct
// index. Segment registers follow the eight general registers.
enum
{
	DOS_REG_AX,
	DOS_REG_CX,
	DOS_REG_DX,
	DOS_REG_BX,
	DOS_REG_SP,
	DOS_REG_BP,
	DOS_REG_SI,
	DOS_REG_DI
};
enum
{
	DOS_SEG_ES,
	DOS_SEG_CS,
	DOS_SEG_SS,
	DOS_SEG_DS,
	DOS_SEG_FS,
	DOS_SEG_GS
};
enum
{
	DOS_REG_SEG = 8
};
// Not registers: where a memory access takes its segment from the instruction - the one its addressing names, or the
// override its prefix does - and a segment_override that is no override.
enum
{
	DOS_SEG_DEFAULT = 0xfe,
	DOS_SEG_NONE = 0xff
};

// A string instruction's repeat prefix.
typedef enum dos_cpu_rep
{
	DOS_REP_NONE = 0,
	DOS_REP_NZ = 1,
	DOS_REP_Z = 2
} dos_cpu_rep;

enum
{
	DOS_FLAG_CF = 0x0001,
	DOS_FLAG_PF = 0x0004,
	DOS_FLAG_AF = 0x0010,
	DOS_FLAG_ZF = 0x0040,
	DOS_FLAG_SF = 0x0080,
	DOS_FLAG_TF = 0x0100,
	DOS_FLAG_IF = 0x0200,
	DOS_FLAG_DF = 0x0400,
	DOS_FLAG_OF = 0x0800
};

enum
{
	DOS_INT_DIVIDE_ERROR = 0,
	DOS_INT_SINGLE_STEP = 1,
	DOS_INT_BREAKPOINT = 3,
	DOS_INT_OVERFLOW = 4,
	DOS_INT_BOUND = 5,
	DOS_INT_INVALID_OPCODE = 6
};

typedef struct dos_cpu_state
{
	uint16_t regs[14];
	uint16_t ip;
	uint16_t flags; // power-on 0202h

	// Prefix and REP state survive between dos_cpu_step calls: one call executes one repetition of a string
	// instruction, so an interrupt can be taken in the middle of a REP exactly as it can on hardware.
	uint8_t opcode;
	bool prefix;
	bool repeating;
	dos_cpu_rep rep;
	uint8_t segment_override; // DOS_SEG_ES to DOS_SEG_GS, or DOS_SEG_NONE
	uint16_t instruction_ip;  // first byte of the instruction, prefixes included

	// The instruction after an STI that set IF, or after a load of SS (of any segment register on an 8086), runs
	// before a hardware interrupt is taken, so SS:SP or the stack switch it completes are not split.
	bool interrupt_shadow;
	bool interrupted; // the instruction raised an interrupt of its own, which clears TF before the trap is checked

	bool halted;
	uint64_t cycles;
	uint64_t instructions; // one per repetition of a string instruction, as dos_cpu_step counts them
} dos_cpu_state;

static inline uint16_t dos_cpu_ax(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_AX];
}
static inline uint16_t dos_cpu_cx(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_CX];
}
static inline uint16_t dos_cpu_dx(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_DX];
}
static inline uint16_t dos_cpu_bx(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_BX];
}
static inline uint16_t dos_cpu_sp(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_SP];
}
static inline uint16_t dos_cpu_bp(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_BP];
}
static inline uint16_t dos_cpu_si(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_SI];
}
static inline uint16_t dos_cpu_di(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_DI];
}
static inline uint16_t dos_cpu_es(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_SEG + DOS_SEG_ES];
}
static inline uint16_t dos_cpu_cs(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_SEG + DOS_SEG_CS];
}
static inline uint16_t dos_cpu_ss(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_SEG + DOS_SEG_SS];
}
static inline uint16_t dos_cpu_ds(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_SEG + DOS_SEG_DS];
}
static inline uint16_t dos_cpu_fs(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_SEG + DOS_SEG_FS];
}
static inline uint16_t dos_cpu_gs(const dos_cpu_state* c)
{
	return c->regs[DOS_REG_SEG + DOS_SEG_GS];
}

static inline void dos_cpu_set_ax(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_AX] = v;
}
static inline void dos_cpu_set_cx(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_CX] = v;
}
static inline void dos_cpu_set_dx(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_DX] = v;
}
static inline void dos_cpu_set_bx(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_BX] = v;
}
static inline void dos_cpu_set_sp(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_SP] = v;
}
static inline void dos_cpu_set_bp(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_BP] = v;
}
static inline void dos_cpu_set_si(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_SI] = v;
}
static inline void dos_cpu_set_di(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_DI] = v;
}
static inline void dos_cpu_set_es(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_SEG + DOS_SEG_ES] = v;
}
static inline void dos_cpu_set_cs(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_SEG + DOS_SEG_CS] = v;
}
static inline void dos_cpu_set_ss(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_SEG + DOS_SEG_SS] = v;
}
static inline void dos_cpu_set_ds(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_SEG + DOS_SEG_DS] = v;
}
static inline void dos_cpu_set_fs(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_SEG + DOS_SEG_FS] = v;
}
static inline void dos_cpu_set_gs(dos_cpu_state* c, uint16_t v)
{
	c->regs[DOS_REG_SEG + DOS_SEG_GS] = v;
}

static inline uint8_t dos_cpu_al(const dos_cpu_state* c)
{
	return (uint8_t)c->regs[DOS_REG_AX];
}
static inline uint8_t dos_cpu_ah(const dos_cpu_state* c)
{
	return (uint8_t)(c->regs[DOS_REG_AX] >> 8);
}
static inline uint8_t dos_cpu_bl(const dos_cpu_state* c)
{
	return (uint8_t)c->regs[DOS_REG_BX];
}
static inline uint8_t dos_cpu_bh(const dos_cpu_state* c)
{
	return (uint8_t)(c->regs[DOS_REG_BX] >> 8);
}
static inline uint8_t dos_cpu_cl(const dos_cpu_state* c)
{
	return (uint8_t)c->regs[DOS_REG_CX];
}
static inline uint8_t dos_cpu_ch(const dos_cpu_state* c)
{
	return (uint8_t)(c->regs[DOS_REG_CX] >> 8);
}
static inline uint8_t dos_cpu_dl(const dos_cpu_state* c)
{
	return (uint8_t)c->regs[DOS_REG_DX];
}
static inline uint8_t dos_cpu_dh(const dos_cpu_state* c)
{
	return (uint8_t)(c->regs[DOS_REG_DX] >> 8);
}

static inline void dos_cpu_set_al(dos_cpu_state* c, uint8_t v)
{
	c->regs[DOS_REG_AX] = (uint16_t)((c->regs[DOS_REG_AX] & 0xff00) | v);
}
static inline void dos_cpu_set_ah(dos_cpu_state* c, uint8_t v)
{
	c->regs[DOS_REG_AX] = (uint16_t)((c->regs[DOS_REG_AX] & 0x00ff) | (v << 8));
}
static inline void dos_cpu_set_bl(dos_cpu_state* c, uint8_t v)
{
	c->regs[DOS_REG_BX] = (uint16_t)((c->regs[DOS_REG_BX] & 0xff00) | v);
}
static inline void dos_cpu_set_bh(dos_cpu_state* c, uint8_t v)
{
	c->regs[DOS_REG_BX] = (uint16_t)((c->regs[DOS_REG_BX] & 0x00ff) | (v << 8));
}
static inline void dos_cpu_set_cl(dos_cpu_state* c, uint8_t v)
{
	c->regs[DOS_REG_CX] = (uint16_t)((c->regs[DOS_REG_CX] & 0xff00) | v);
}
static inline void dos_cpu_set_ch(dos_cpu_state* c, uint8_t v)
{
	c->regs[DOS_REG_CX] = (uint16_t)((c->regs[DOS_REG_CX] & 0x00ff) | (v << 8));
}
static inline void dos_cpu_set_dl(dos_cpu_state* c, uint8_t v)
{
	c->regs[DOS_REG_DX] = (uint16_t)((c->regs[DOS_REG_DX] & 0xff00) | v);
}
static inline void dos_cpu_set_dh(dos_cpu_state* c, uint8_t v)
{
	c->regs[DOS_REG_DX] = (uint16_t)((c->regs[DOS_REG_DX] & 0x00ff) | (v << 8));
}

// Byte register encoding: 0-3 are AL CL DL BL, 4-7 are AH CH DH BH.
static inline uint8_t dos_cpu_reg8(const dos_cpu_state* c, uint32_t i)
{
	const uint16_t r = c->regs[i & 3];
	return (uint8_t)(i < 4 ? r : r >> 8);
}

static inline void dos_cpu_set_reg8(dos_cpu_state* c, uint32_t i, uint8_t v)
{
	uint16_t* r = &c->regs[i & 3];
	if (i < 4)
	{
		*r = (uint16_t)((*r & 0xff00) | v);
	}
	else
	{
		*r = (uint16_t)((*r & 0x00ff) | (v << 8));
	}
}

static inline bool dos_cpu_cf(const dos_cpu_state* c)
{
	return (c->flags & DOS_FLAG_CF) != 0;
}
static inline bool dos_cpu_zf(const dos_cpu_state* c)
{
	return (c->flags & DOS_FLAG_ZF) != 0;
}
static inline bool dos_cpu_sf(const dos_cpu_state* c)
{
	return (c->flags & DOS_FLAG_SF) != 0;
}
static inline bool dos_cpu_if(const dos_cpu_state* c)
{
	return (c->flags & DOS_FLAG_IF) != 0;
}
static inline bool dos_cpu_tf(const dos_cpu_state* c)
{
	return (c->flags & DOS_FLAG_TF) != 0;
}
static inline bool dos_cpu_df(const dos_cpu_state* c)
{
	return (c->flags & DOS_FLAG_DF) != 0;
}
static inline bool dos_cpu_of(const dos_cpu_state* c)
{
	return (c->flags & DOS_FLAG_OF) != 0;
}

static inline void dos_cpu_set_flag(dos_cpu_state* c, uint16_t mask, bool on)
{
	c->flags = (uint16_t)(on ? (c->flags | mask) : (c->flags & ~mask));
}

void dos_cpu_reset(dos_cpu_state* c);

// Executes one instruction (or one repetition of a string instruction) and
// returns the cycles it cost. Hardware interrupts are taken at entry.
uint32_t dos_cpu_step(dos_machine* s);

// Pushes flags/CS/IP and vectors through the IVT, exactly as INT n does.
void dos_cpu_interrupt(dos_machine* s, uint8_t vector);

// Rewrites the flags word an IRET will pop, so an intercepted DOS or BIOS call
// can return a status in CF the way the real service does.
void dos_cpu_set_iret_flag(dos_machine* s, uint16_t mask, bool on);

#ifdef __cplusplus
}
#endif

#endif
