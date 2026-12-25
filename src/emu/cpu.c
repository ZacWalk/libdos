// libdos by Zac Walker
//
// 8086/80186 interpreter, with the 80386's two-byte opcodes in their 16-bit
// forms. One call to dos_cpu_step executes one instruction, or one repetition
// of a string instruction, so an interrupt can land in the middle of a REP
// exactly as it does on hardware.
//
// See NOTICE.md for the decoder's attribution and licence.

#include "cpu.h"

#include "machine-state.h"

#include <inttypes.h>
#include <stdio.h>

// clang-format off
static const uint8_t parity_table[256] = {
	4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
	0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
	0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
	4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
	0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
	4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
	4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
	0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
	0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
	4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
	4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
	0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
	4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
	0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
	0, 4, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0, 4, 4, 0,
	4, 0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4, 0, 0, 4,
};
// clang-format on

// clang-format off
static const bool missing_table[4][256] = {
	// 80386
	{false},
	// 80186
	{
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, true,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, true, true, true, true, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
	},
	// 8086
	{
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, true,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		true, true, false, false, false, false, false, false, true, true, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
	},
	// 8086 without a coprocessor
	{
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, true,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		true, true, true, true, true, true, true, true, true, true, true, true, true, true, true, true,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, true, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		true, true, false, false, false, false, false, false, true, true, false, false, false, false, false, false,
		false, false, false, false, false, false, false, false, true, true, true, true, true, true, true, true,
		false, false, false, false, false, false, false, false, false, false, false, false, false, false, false, false,
		true, false, false, false, true, false, false, false, false, false, false, false, false, false, false, false,
	},
};
// clang-format on

// One decoded instruction. Everything that has to survive between
// repetitions of a string instruction lives in dos_cpu_state instead.
typedef struct x86
{
	dos_machine* s;
	dos_cpu_state* c;

	uint16_t address;
	bool use_memory;
	uint8_t mod_rm;
	uint32_t segment; // the addressing's own segment register, DOS_SEG_*
	bool word_size;
	bool source_is_rm;
	uint32_t data;
	uint32_t source;
	uint32_t destination;
	uint32_t alu_operation; // 0 to 7: ADD, OR, ADC, SBB, AND, SUB, XOR, CMP
	uint16_t saved_ip;
	uint16_t saved_cs;
	uint32_t cycles;
	bool trap_shadow; // a load of SS: no single-step trap after this instruction
} x86;

static inline void undefined(x86* x, const char* what)
{
	dos_cpu_state* c = x->c;
	char reason[96] = {0};
	snprintf(reason, sizeof(reason), "%s at %04" PRIX16 ":%04" PRIX16, what, dos_cpu_cs(c), c->ip);
	// An 8086 model stops rather than carrying on past an encoding
	// that means nothing, which is what testing for one is for.
	if (x->s->model >= DOS_CPU_I8086)
	{
		dos_machine_fault(x->s, DD_MALFORMED, dd_string_cstr(reason));
	}
	else if (x->s->error.text[0] == 0)
	{
		(void)dd_fail(&x->s->error, DD_MALFORMED, dd_string_cstr(reason));
	}
}

// The instructions a model does not have, as a table per model so the
// check is one lookup on every instruction.
static inline bool missing(const x86* x, uint8_t opcode)
{
	return missing_table[x->s->model][opcode];
}

// A segment register field, in *out: 4-7 repeat ES-DS on an 8086, and name FS, GS or nothing on a 386. False, with the
// encoding reported, for a field that names no register.
static inline bool segment_register(x86* x, uint32_t field, uint32_t* out)
{
	if (x->s->model >= DOS_CPU_I8086)
	{
		*out = field & 3;
		return true;
	}
	if (field > DOS_SEG_GS)
	{
		undefined(x, "invalid segment register");
		return false;
	}
	*out = field;
	return true;
}

// After a segment register is loaded by MOV or POP. A load of SS holds off hardware interrupts and the single-step trap
// for one instruction, so the MOV SP that normally follows completes the switch of stacks first; an 8086 does this
// for a load of any segment register.
static inline void segment_loaded(x86* x, uint32_t segment)
{
	if (segment == DOS_SEG_SS || x->s->model >= DOS_CPU_I8086)
	{
		x->c->interrupt_shadow = true;
		x->trap_shadow = true;
	}
}

static inline uint32_t physical(x86* x, uint16_t offset, uint32_t seg)
{
	dos_cpu_state* c = x->c;
	uint32_t sr = seg;
	if (sr == DOS_SEG_DEFAULT)
	{
		sr = x->segment;
		if (c->segment_override != DOS_SEG_NONE)
		{
			sr = c->segment_override;
		}
	}
	return (((uint32_t)c->regs[DOS_REG_SEG + sr] << 4) + offset) & 0xfffff;
}

static inline uint8_t read_byte(x86* x, uint16_t offset, uint32_t seg)
{
	return dos_mem_read8(x->s, physical(x, offset, seg));
}

static inline uint16_t read_word(x86* x, uint16_t offset, uint32_t seg)
{
	return (uint16_t)(dos_mem_read8(x->s, physical(x, offset, seg)) |
	                  (dos_mem_read8(x->s, physical(x, (uint16_t)(offset + 1), seg)) << 8));
}

static inline void write_byte(x86* x, uint8_t value, uint16_t offset, uint32_t seg)
{
	dos_mem_write8(x->s, physical(x, offset, seg), value);
}

static inline void write_word(x86* x, uint16_t value, uint16_t offset, uint32_t seg)
{
	dos_mem_write8(x->s, physical(x, offset, seg), (uint8_t)value);
	dos_mem_write8(x->s, physical(x, (uint16_t)(offset + 1), seg), (uint8_t)(value >> 8));
}

static inline uint16_t read_wb(x86* x, uint16_t offset, uint32_t seg)
{
	return x->word_size ? read_word(x, offset, seg) : read_byte(x, offset, seg);
}

static inline void write_wb(x86* x, uint16_t value, uint16_t offset, uint32_t seg)
{
	if (x->word_size)
	{
		write_word(x, value, offset, seg);
	}
	else
	{
		write_byte(x, (uint8_t)value, offset, seg);
	}
}

static inline uint8_t fetch_byte(x86* x)
{
	dos_cpu_state* c = x->c;
	const uint8_t b = read_byte(x, c->ip, DOS_SEG_CS);
	++c->ip;
	return b;
}

static inline uint16_t fetch_word(x86* x)
{
	uint16_t w = fetch_byte(x);
	w = (uint16_t)(w | (fetch_byte(x) << 8));
	return w;
}

static inline uint16_t fetch(x86* x, bool ws)
{
	return ws ? fetch_word(x) : fetch_byte(x);
}
static inline uint16_t sign_extend(uint8_t v)
{
	return (uint16_t)(v + (v < 0x80 ? 0 : 0xff00));
}
static inline uint32_t mod_rm_reg(const x86* x)
{
	return (x->mod_rm >> 3) & 7u;
}

static inline void jump(x86* x, uint16_t target)
{
	x->c->ip = target;
}

static inline void jump_short(x86* x, uint8_t offset, bool taken)
{
	if (taken)
	{
		jump(x, (uint16_t)(x->c->ip + sign_extend(offset)));
		x->cycles += 12;
	}
}

static inline bool cf(const x86* x)
{
	return dos_cpu_cf(x->c);
}
static inline bool pf(const x86* x)
{
	return (x->c->flags & DOS_FLAG_PF) != 0;
}
static inline bool af(const x86* x)
{
	return (x->c->flags & DOS_FLAG_AF) != 0;
}
static inline bool zf(const x86* x)
{
	return dos_cpu_zf(x->c);
}
static inline bool sf(const x86* x)
{
	return dos_cpu_sf(x->c);
}
static inline bool df(const x86* x)
{
	return dos_cpu_df(x->c);
}
static inline bool of(const x86* x)
{
	return dos_cpu_of(x->c);
}

// The low four bits of a Jcc, SETcc or CMOVcc opcode, inversion included.
static inline bool test_condition(const x86* x, uint32_t cc)
{
	bool taken;
	switch (cc & 0x0e)
	{
	case 0x00: taken = of(x); break;
	case 0x02: taken = cf(x); break;
	case 0x04: taken = zf(x); break;
	case 0x06: taken = cf(x) || zf(x); break;
	case 0x08: taken = sf(x); break;
	case 0x0a: taken = pf(x); break;
	case 0x0c: taken = sf(x) != of(x); break;
	default: taken = sf(x) != of(x) || zf(x); break;
	}
	return taken == ((cc & 1) == 0);
}

static inline void set_cf(x86* x, bool v)
{
	dos_cpu_set_flag(x->c, DOS_FLAG_CF, v);
}
static inline void set_af(x86* x, bool v)
{
	dos_cpu_set_flag(x->c, DOS_FLAG_AF, v);
}
static inline void set_of(x86* x, bool v)
{
	dos_cpu_set_flag(x->c, DOS_FLAG_OF, v);
}
static inline void set_if(x86* x, bool v)
{
	dos_cpu_set_flag(x->c, DOS_FLAG_IF, v);
}
static inline void set_df(x86* x, bool v)
{
	dos_cpu_set_flag(x->c, DOS_FLAG_DF, v);
}
// clang-format off
static inline void set_ca(x86* x) { set_cf(x, true); set_af(x, true); }
static inline void clear_ca(x86* x) { set_cf(x, false); set_af(x, false); }
static inline void clear_cao(x86* x) { clear_ca(x); set_of(x, false); }

static inline void set_pf(x86* x)
{
	x->c->flags = (uint16_t)((x->c->flags & ~DOS_FLAG_PF) | parity_table[x->data & 0xff]);
}
static inline void set_zf(x86* x)
{
	dos_cpu_set_flag(x->c, DOS_FLAG_ZF, (x->data & (x->word_size ? 0xffff : 0xff)) == 0);
}
static inline void set_sf(x86* x)
{
	dos_cpu_set_flag(x->c, DOS_FLAG_SF, (x->data & (x->word_size ? 0x8000 : 0x80)) != 0);
}
static inline void set_pzs(x86* x) { set_pf(x); set_zf(x); set_sf(x); }
// clang-format on

static inline void bitwise(x86* x, uint16_t value)
{
	x->data = value;
	clear_cao(x);
	set_pzs(x);
}

static inline void test_op(x86* x, uint16_t d, uint16_t sv)
{
	x->destination = d;
	x->source = sv;
	bitwise(x, (uint16_t)(x->destination & x->source));
}

// clang-format off
static inline void do_af(x86* x) { set_af(x, ((x->data ^ x->source ^ x->destination) & 0x10) != 0); }
static inline void do_cf(x86* x) { set_cf(x, (x->data & (x->word_size ? 0x10000 : 0x100)) != 0); }
static inline void set_capzs(x86* x) { set_pzs(x); do_af(x); do_cf(x); }
// clang-format on

static inline void set_of_add(x86* x)
{
	const uint32_t t = (x->data ^ x->source) & (x->data ^ x->destination);
	set_of(x, (t & (x->word_size ? 0x8000 : 0x80)) != 0);
}

static inline void set_of_sub(x86* x)
{
	const uint32_t t = (x->destination ^ x->source) & (x->data ^ x->destination);
	set_of(x, (t & (x->word_size ? 0x8000 : 0x80)) != 0);
}

static inline void set_of_rotate(x86* x)
{
	set_of(x, ((x->data ^ x->destination) & (x->word_size ? 0x8000 : 0x80)) != 0);
}

static inline void add(x86* x)
{
	x->data = x->destination + x->source;
	set_capzs(x);
	set_of_add(x);
}

static inline void sub(x86* x)
{
	x->data = x->destination - x->source;
	set_capzs(x);
	set_of_sub(x);
}

static inline void do_alu(x86* x)
{
	switch (x->alu_operation)
	{
	case 0: add(x); break;
	case 1: bitwise(x, (uint16_t)(x->destination | x->source)); break;
	case 2: // ADC: the carry is added with the source, not into it, so AF and OF see the operands as given
		x->data = x->destination + x->source + (cf(x) ? 1u : 0u);
		set_capzs(x);
		set_of_add(x);
		break;
	case 3: // SBB
		x->data = x->destination - x->source - (cf(x) ? 1u : 0u);
		set_capzs(x);
		set_of_sub(x);
		break;
	case 4: test_op(x, (uint16_t)x->destination, (uint16_t)x->source); break;
	case 5: sub(x); break;
	case 6: bitwise(x, (uint16_t)(x->destination ^ x->source)); break;
	default: sub(x); break; // CMP
	}
}

// What a string instruction moves SI and DI by: one element on, or back when DF is set, as a 16-bit register wraps.
static inline uint16_t string_step(const x86* x)
{
	const uint16_t r = x->word_size ? 2 : 1;
	return df(x) ? (uint16_t)(0x10000u - r) : r;
}

static inline uint16_t lods(x86* x)
{
	dos_cpu_state* c = x->c;
	x->address = dos_cpu_si(c);
	dos_cpu_set_si(c, (uint16_t)(dos_cpu_si(c) + string_step(x)));
	x->segment = DOS_SEG_DS;
	return read_wb(x, x->address, DOS_SEG_DEFAULT);
}

static inline uint16_t lods_di(x86* x)
{
	dos_cpu_state* c = x->c;
	x->address = dos_cpu_di(c);
	dos_cpu_set_di(c, (uint16_t)(dos_cpu_di(c) + string_step(x)));
	return read_wb(x, x->address, DOS_SEG_ES);
}

static inline void stos(x86* x, uint16_t value)
{
	dos_cpu_state* c = x->c;
	x->address = dos_cpu_di(c);
	dos_cpu_set_di(c, (uint16_t)(dos_cpu_di(c) + string_step(x)));
	write_wb(x, value, x->address, DOS_SEG_ES);
}

static inline void do_rep(x86* x, bool compare)
{
	dos_cpu_state* c = x->c;
	if (c->rep == DOS_REP_NONE || dos_cpu_cx(c) == 0)
	{
		return;
	}
	dos_cpu_set_cx(c, (uint16_t)(dos_cpu_cx(c) - 1));
	c->repeating = dos_cpu_cx(c) != 0 && (!compare || zf(x) != (c->rep == DOS_REP_NZ));
	x->cycles += 9;
}

static inline void push(x86* x, uint16_t value)
{
	dos_cpu_state* c = x->c;
	dos_cpu_set_sp(c, (uint16_t)(dos_cpu_sp(c) - 2));
	write_word(x, value, dos_cpu_sp(c), DOS_SEG_SS);
}

static inline uint16_t pop(x86* x)
{
	dos_cpu_state* c = x->c;
	const uint16_t r = read_word(x, dos_cpu_sp(c), DOS_SEG_SS);
	dos_cpu_set_sp(c, (uint16_t)(dos_cpu_sp(c) + 2));
	return r;
}

static inline uint16_t* mod_rm_rw(x86* x)
{
	return &x->c->regs[mod_rm_reg(x)];
}

static inline uint16_t get_reg(const x86* x)
{
	const dos_cpu_state* c = x->c;
	return x->word_size ? c->regs[(x->mod_rm >> 3) & 7] : dos_cpu_reg8(c, (x->mod_rm >> 3) & 7);
}

static inline void set_reg(x86* x, uint16_t value)
{
	dos_cpu_state* c = x->c;
	if (x->word_size)
	{
		c->regs[(x->mod_rm >> 3) & 7] = value;
	}
	else
	{
		dos_cpu_set_reg8(c, (x->mod_rm >> 3) & 7, (uint8_t)value);
	}
}

static inline uint16_t get_accum(const x86* x)
{
	const dos_cpu_state* c = x->c;
	return x->word_size ? dos_cpu_ax(c) : dos_cpu_al(c);
}

static inline void set_accum(x86* x)
{
	dos_cpu_state* c = x->c;
	if (x->word_size)
	{
		dos_cpu_set_ax(c, (uint16_t)x->data);
	}
	else
	{
		dos_cpu_set_al(c, (uint8_t)x->data);
	}
}

static inline uint16_t effective_address(x86* x)
{
	dos_cpu_state* c = x->c;
	x->mod_rm = fetch_byte(x);
	x->use_memory = true;
	switch (x->mod_rm & 7)
	{
		// clang-format off
	case 0: x->segment = DOS_SEG_DS; x->address = (uint16_t)(dos_cpu_bx(c) + dos_cpu_si(c)); break;
	case 1: x->segment = DOS_SEG_DS; x->address = (uint16_t)(dos_cpu_bx(c) + dos_cpu_di(c)); break;
	case 2: x->segment = DOS_SEG_SS; x->address = (uint16_t)(dos_cpu_bp(c) + dos_cpu_si(c)); break;
	case 3: x->segment = DOS_SEG_SS; x->address = (uint16_t)(dos_cpu_bp(c) + dos_cpu_di(c)); break;
	case 4: x->segment = DOS_SEG_DS; x->address = dos_cpu_si(c); break;
	case 5: x->segment = DOS_SEG_DS; x->address = dos_cpu_di(c); break;
	case 6: x->segment = DOS_SEG_SS; x->address = dos_cpu_bp(c); break;
	default: x->segment = DOS_SEG_DS; x->address = dos_cpu_bx(c); break;
		// clang-format on
	}
	switch (x->mod_rm & 0xc0)
	{
	case 0x00:
		if ((x->mod_rm & 0xc7) == 6)
		{
			x->segment = DOS_SEG_DS;
			x->address = fetch_word(x);
		}
		x->cycles += 6;
		break;
	case 0x40:
		x->address = (uint16_t)(x->address + sign_extend(fetch_byte(x)));
		x->cycles += 8;
		break;
	case 0x80:
		x->address = (uint16_t)(x->address + fetch_word(x));
		x->cycles += 8;
		break;
	default:
		x->use_memory = false;
		x->address = (uint16_t)(x->mod_rm & 7);
		break;
	}
	return x->address;
}

static inline uint16_t read_ea_again(x86* x)
{
	dos_cpu_state* c = x->c;
	if (!x->use_memory)
	{
		return x->word_size ? c->regs[x->address] : dos_cpu_reg8(c, x->address);
	}
	return read_wb(x, x->address, DOS_SEG_DEFAULT);
}

static inline uint16_t read_ea(x86* x)
{
	effective_address(x);
	return read_ea_again(x);
}

static inline uint16_t read_io(dos_machine* s, uint16_t port, bool word_size)
{
	const uint16_t lo = dos_io_read8(s, port);
	if (!word_size)
	{
		return lo;
	}
	const uint16_t hi = dos_io_read8(s, (uint16_t)(port + 1));
	return (uint16_t)((uint32_t)lo | ((uint32_t)hi << 8));
}

static inline void write_ea_again(x86* x, uint16_t value)
{
	dos_cpu_state* c = x->c;
	if (!x->use_memory)
	{
		if (x->word_size)
		{
			c->regs[x->address] = value;
		}
		else
		{
			dos_cpu_set_reg8(c, x->address, (uint8_t)value);
		}
	}
	else
	{
		write_wb(x, value, x->address, DOS_SEG_DEFAULT);
	}
}

static inline void write_ea(x86* x, uint16_t value)
{
	effective_address(x);
	write_ea_again(x, value);
}

static inline bool far_load(x86* x)
{
	if (!x->use_memory)
	{
		undefined(x, "far pointer needs memory operand");
		return false;
	}
	x->saved_ip = read_word(x, x->address, DOS_SEG_DEFAULT);
	x->saved_cs = read_word(x, (uint16_t)(x->address + 2), DOS_SEG_DEFAULT);
	return true;
}

static inline void far_jump(x86* x)
{
	dos_cpu_set_cs(x->c, x->saved_cs);
	jump(x, x->saved_ip);
}

static inline void far_call(x86* x)
{
	push(x, dos_cpu_cs(x->c));
	push(x, x->c->ip);
	far_jump(x);
}

static inline void call_near(x86* x, uint16_t target)
{
	push(x, x->c->ip);
	jump(x, target);
}

static inline uint16_t inc_dec(x86* x, bool decrement)
{
	x->source = 1;
	if (!decrement)
	{
		x->data = x->destination + x->source;
		set_of_add(x);
	}
	else
	{
		x->data = x->destination - x->source;
		set_of_sub(x);
	}
	do_af(x);
	set_pzs(x);
	return (uint16_t)x->data;
}

static inline void divide_overflow(x86* x)
{
	if (x->s->model == DOS_CPU_I386)
	{
		x->c->ip = x->c->instruction_ip;
	}
	dos_cpu_interrupt(x->s, DOS_INT_DIVIDE_ERROR);
}

static inline void divide(x86* x, uint16_t operand, bool signed_division)
{
	dos_cpu_state* c = x->c;
	const uint32_t dividend = x->word_size ? ((uint32_t)dos_cpu_dx(c) << 16) | dos_cpu_ax(c) : dos_cpu_ax(c);
	if (operand == 0)
	{
		divide_overflow(x);
		return;
	}

	uint16_t quotient;
	uint16_t remainder;
	if (signed_division)
	{
		const int64_t numerator = x->word_size ? (int32_t)dividend : (int16_t)dividend;
		const int32_t divisor = x->word_size ? (int16_t)operand : (int8_t)operand;
		const int64_t value = numerator / divisor;
		if (value < (x->word_size ? INT16_MIN : INT8_MIN) || value > (x->word_size ? INT16_MAX : INT8_MAX))
		{
			divide_overflow(x);
			return;
		}
		quotient = (uint16_t)value;
		remainder = (uint16_t)(numerator % divisor);
	}
	else
	{
		const uint32_t value = dividend / operand;
		if (value > (x->word_size ? (uint32_t)UINT16_MAX : (uint32_t)UINT8_MAX))
		{
			divide_overflow(x);
			return;
		}
		quotient = (uint16_t)value;
		remainder = (uint16_t)(dividend % operand);
	}

	if (x->word_size)
	{
		dos_cpu_set_ax(c, quotient);
		dos_cpu_set_dx(c, remainder);
	}
	else
	{
		dos_cpu_set_al(c, (uint8_t)quotient);
		dos_cpu_set_ah(c, (uint8_t)remainder);
	}
}

static inline void rotate_shift(x86* x)
{
	while (x->source != 0)
	{
		x->destination = x->data;
		switch (mod_rm_reg(x))
		{
		case 0: // ROL
			x->data <<= 1;
			do_cf(x);
			x->data |= cf(x) ? 1 : 0;
			set_of_rotate(x);
			break;
		case 1: // ROR
			set_cf(x, (x->data & 1) != 0);
			x->data >>= 1;
			if (cf(x))
			{
				x->data |= x->word_size ? 0x8000 : 0x80;
			}
			set_of_rotate(x);
			break;
		case 2: // RCL
			x->data = (x->data << 1) | (cf(x) ? 1 : 0);
			do_cf(x);
			set_of_rotate(x);
			break;
		case 3: // RCR
			x->data >>= 1;
			if (cf(x))
			{
				x->data |= x->word_size ? 0x8000 : 0x80;
			}
			set_cf(x, (x->destination & 1) != 0);
			set_of_rotate(x);
			break;
		case 4:
		case 6: // SHL / SAL
			x->data <<= 1;
			do_cf(x);
			set_of_rotate(x);
			set_pzs(x);
			break;
		case 5: // SHR
			set_cf(x, (x->data & 1) != 0);
			x->data >>= 1;
			set_of_rotate(x);
			set_af(x, true);
			set_pzs(x);
			break;
		default: // SAR
			set_cf(x, (x->data & 1) != 0);
			x->data >>= 1;
			x->data |= x->destination & (x->word_size ? 0x8000 : 0x80);
			set_of_rotate(x);
			set_af(x, true);
			set_pzs(x);
			break;
		}
		--x->source;
		++x->cycles;
	}
}

static inline void imul_immediate(x86* x, uint16_t immediate)
{
	const int32_t a = (int16_t)x->data;
	const int32_t b = (int16_t)immediate;
	const int32_t r = a * b;
	set_reg(x, (uint16_t)r);
	const bool overflow = r != (int16_t)r;
	set_cf(x, overflow);
	set_of(x, overflow);
	x->cycles += 20;
}

// BT/BTS/BTR/BTC, with the effective address already decoded. A memory
// operand is indexed by the whole bit offset, so the bit selected can lie
// outside the word the modrm names: the words are counted down from it for a
// negative offset, as the 386 counts them.
static inline void bit_operation(x86* x, uint32_t operation, int32_t offset)
{
	dos_cpu_state* c = x->c;
	const uint32_t bit = (uint32_t)offset & 15u;
	const int32_t word = offset >= 0 ? offset / 16 : (offset - 15) / 16;
	const uint16_t at = (uint16_t)(x->address + (uint32_t)word * 2u);
	uint16_t value = x->use_memory ? read_word(x, at, DOS_SEG_DEFAULT) : c->regs[x->address];
	set_cf(x, ((value >> bit) & 1) != 0);
	switch (operation)
	{
	case 0: return; // BT reads only
	case 1: value = (uint16_t)(value | (1u << bit)); break;
	case 2: value = (uint16_t)(value & ~(1u << bit)); break;
	default: value = (uint16_t)(value ^ (1u << bit)); break;
	}
	if (x->use_memory)
	{
		write_word(x, value, at, DOS_SEG_DEFAULT);
	}
	else
	{
		c->regs[x->address] = value;
	}
	x->cycles += 6;
}

// SHLD/SHRD, with the effective address already decoded.
static inline void shift_double(x86* x, bool left, uint16_t other, uint32_t count)
{
	count &= 31;
	if (count == 0)
	{
		return;
	}
	const uint16_t value = read_ea_again(x);
	if (count > 16)
	{
		// Undefined on a 386 for a 16-bit operand; leave it alone.
		x->cycles += 3;
		return;
	}
	const uint32_t pair = left ? ((uint32_t)value << 16) | other : ((uint32_t)other << 16) | value;
	const uint32_t shifted = left ? pair << count : pair >> count;
	set_cf(x, ((left ? value >> (16 - count) : value >> (count - 1)) & 1) != 0);
	x->destination = value;
	x->data = left ? shifted >> 16 : shifted & 0xffff;
	x->word_size = true;
	set_pzs(x);
	if (count == 1)
	{
		set_of_rotate(x);
	}
	write_ea_again(x, (uint16_t)x->data);
	x->cycles += 3 + count;
}

static void push16(dos_machine* s, uint16_t value)
{
	dos_cpu_state* c = &s->cpu;
	dos_cpu_set_sp(c, (uint16_t)(dos_cpu_sp(c) - 2));
	dos_mem_write16(s, (((uint32_t)dos_cpu_ss(c) << 4) + dos_cpu_sp(c)) & 0xfffff, value);
}

static void execute(x86* x)
{
	dos_cpu_state* c = x->c;
	dos_machine* s = x->s;
	if (!c->repeating)
	{
		if (!c->prefix)
		{
			c->segment_override = DOS_SEG_NONE;
			c->rep = DOS_REP_NONE;
			c->instruction_ip = c->ip;
		}
		c->prefix = false;
		c->opcode = fetch_byte(x);
	}

	const uint8_t opcode = c->opcode;
	if (s->model != DOS_CPU_I386 && missing(x, opcode))
	{
		static const char* const names[] = {"an 80386", "an 80186", "an 8086", "an 8086 without a coprocessor"};
		char reason[128] = {0};
		snprintf(reason, sizeof(reason), "opcode %02" PRIX8 "h at %04" PRIX16 ":%04" PRIX16 " is not available on %s",
		         opcode, dos_cpu_cs(c), c->instruction_ip, names[s->model]);
		dos_machine_fault(s, DD_UNSUPPORTED, dd_string_cstr(reason));
		return;
	}
	x->word_size = (opcode & 1) != 0;
	x->source_is_rm = (opcode & 2) != 0;
	const uint32_t operation = (opcode >> 3) & 7u;
	bool taken = false;

	switch (opcode)
	{
		// clang-format off
	case 0x00: case 0x01: case 0x02: case 0x03:
	case 0x08: case 0x09: case 0x0a: case 0x0b:
	case 0x10: case 0x11: case 0x12: case 0x13:
	case 0x18: case 0x19: case 0x1a: case 0x1b:
	case 0x20: case 0x21: case 0x22: case 0x23:
	case 0x28: case 0x29: case 0x2a: case 0x2b:
	case 0x30: case 0x31: case 0x32: case 0x33:
	case 0x38: case 0x39: case 0x3a: case 0x3b: // alu rm,r
		// clang-format on
		x->data = read_ea(x);
		if (!x->source_is_rm)
		{
			x->destination = x->data;
			x->source = get_reg(x);
		}
		else
		{
			x->destination = get_reg(x);
			x->source = x->data;
		}
		x->alu_operation = operation;
		do_alu(x);
		if (x->alu_operation != 7)
		{
			if (!x->source_is_rm)
			{
				write_ea_again(x, (uint16_t)x->data);
			}
			else
			{
				set_reg(x, (uint16_t)x->data);
			}
		}
		break;

		// clang-format off
	case 0x04: case 0x05: case 0x0c: case 0x0d:
	case 0x14: case 0x15: case 0x1c: case 0x1d:
	case 0x24: case 0x25: case 0x2c: case 0x2d:
	case 0x34: case 0x35: case 0x3c: case 0x3d: // alu accum,imm
		// clang-format on
		x->destination = get_accum(x);
		x->source = fetch(x, x->word_size);
		x->alu_operation = operation;
		do_alu(x);
		if (x->alu_operation != 7)
		{
			set_accum(x);
		}
		break;

	case 0x06:
	case 0x0e:
	case 0x16:
	case 0x1e: // PUSH segreg
		push(x, c->regs[DOS_REG_SEG + operation]);
		break;

	case 0x07:
	case 0x17:
	case 0x1f: // POP segreg
		c->regs[DOS_REG_SEG + operation] = pop(x);
		segment_loaded(x, operation);
		break;

	case 0x26:
	case 0x2e:
	case 0x36:
	case 0x3e: // segment override
		c->segment_override = (uint8_t)(operation - 4);
		c->prefix = true;
		x->cycles = 2;
		break;

	case 0x64:
	case 0x65: // FS/GS override (80386)
		c->segment_override = opcode == 0x64 ? DOS_SEG_FS : DOS_SEG_GS;
		c->prefix = true;
		x->cycles = 2;
		break;

	case 0x27: // DAA
	case 0x2f: // DAS
		if (af(x) || (dos_cpu_al(c) & 0x0f) > 9)
		{
			// Bit 8 of the sum is the carry out of AL, or for DAS the borrow.
			x->data = opcode == 0x27 ? dos_cpu_al(c) + 6u : dos_cpu_al(c) - 6u;
			dos_cpu_set_al(c, (uint8_t)x->data);
			set_af(x, true);
			if ((x->data & 0x100) != 0)
			{
				set_cf(x, true);
			}
		}
		set_cf(x, cf(x) || dos_cpu_al(c) > 0x9f);
		if (cf(x))
		{
			dos_cpu_set_al(c, (uint8_t)(dos_cpu_al(c) + (opcode == 0x27 ? 0x60 : -0x60)));
		}
		x->word_size = false;
		x->data = dos_cpu_al(c);
		set_pzs(x);
		break;

	case 0x37: // AAA
	case 0x3f: // AAS
		if (af(x) || (dos_cpu_al(c) & 0xf) > 9)
		{
			dos_cpu_set_al(c, (uint8_t)(dos_cpu_al(c) + (opcode == 0x37 ? 6 : -6)));
			dos_cpu_set_ah(c, (uint8_t)(dos_cpu_ah(c) + (opcode == 0x37 ? 1 : -1)));
			set_ca(x);
		}
		else
		{
			clear_ca(x);
		}
		dos_cpu_set_al(c, (uint8_t)(dos_cpu_al(c) & 0x0f));
		break;

		// clang-format off
	case 0x40: case 0x41: case 0x42: case 0x43:
	case 0x44: case 0x45: case 0x46: case 0x47:
	case 0x48: case 0x49: case 0x4a: case 0x4b:
	case 0x4c: case 0x4d: case 0x4e: case 0x4f: // INC/DEC rw
		// clang-format on
		x->destination = c->regs[opcode & 7];
		x->word_size = true;
		c->regs[opcode & 7] = inc_dec(x, (opcode & 8) != 0);
		x->cycles = 3;
		break;

		// clang-format off
	case 0x50: case 0x51: case 0x52: case 0x53:
	case 0x54: case 0x55: case 0x56: case 0x57: // PUSH rw
		// clang-format on
		// An 8086 pushes SP as it is after the decrement; later chips push
		// the value it had, and a program can tell them apart by it.
		push(x, opcode == 0x54 && s->model >= DOS_CPU_I8086 ? (uint16_t)(dos_cpu_sp(c) - 2) : c->regs[opcode & 7]);
		x->cycles = 11;
		break;

		// clang-format off
	case 0x58: case 0x59: case 0x5a: case 0x5b:
	case 0x5c: case 0x5d: case 0x5e: case 0x5f: // POP rw
		// clang-format on
		c->regs[opcode & 7] = pop(x);
		x->cycles = 8;
		break;

	case 0x60: // PUSHA (80186)
	{
		const uint16_t old_sp = dos_cpu_sp(c);
		for (uint32_t i = 0; i < 8; ++i)
		{
			push(x, i == DOS_REG_SP ? old_sp : c->regs[i]);
		}
		x->cycles = 36;
		break;
	}

	case 0x61: // POPA (80186)
		for (uint32_t n = 0; n < 8; ++n)
		{
			const uint32_t i = 7 - n;
			const uint16_t v = pop(x);
			if (i != DOS_REG_SP)
			{
				c->regs[i] = v;
			}
		}
		x->cycles = 51;
		break;

	case 0x62: // BOUND (80186)
	{
		x->word_size = true;
		effective_address(x);
		if (!x->use_memory)
		{
			undefined(x, "BOUND needs a memory operand");
			break;
		}
		const uint16_t index = get_reg(x);
		const int16_t lower = (int16_t)read_word(x, x->address, DOS_SEG_DEFAULT);
		const int16_t upper = (int16_t)read_word(x, (uint16_t)(x->address + 2), DOS_SEG_DEFAULT);
		if ((int16_t)index < lower || (int16_t)index > upper)
		{
			// A fault: the handler returns to the BOUND, prefixes included, to try it again.
			c->ip = c->instruction_ip;
			dos_cpu_interrupt(s, DOS_INT_BOUND);
		}
		break;
	}

	case 0x68: // PUSH imm16 (80186)
		push(x, fetch_word(x));
		break;

	case 0x69: // IMUL r,rm,imm16 (80186)
		x->word_size = true;
		x->data = read_ea(x);
		imul_immediate(x, fetch_word(x));
		break;

	case 0x6a: // PUSH imm8 (80186)
		push(x, sign_extend(fetch_byte(x)));
		break;

	case 0x6b: // IMUL r,rm,imm8 (80186)
		x->word_size = true;
		x->data = read_ea(x);
		imul_immediate(x, sign_extend(fetch_byte(x)));
		break;

	case 0x6c:
	case 0x6d: // INSB/INSW (80186)
		if (c->rep == DOS_REP_NONE || dos_cpu_cx(c) != 0)
		{
			stos(x, read_io(s, dos_cpu_dx(c), x->word_size));
		}
		do_rep(x, false);
		break;

	case 0x6e:
	case 0x6f: // OUTSB/OUTSW (80186)
		if (c->rep == DOS_REP_NONE || dos_cpu_cx(c) != 0)
		{
			const uint16_t v = lods(x);
			dos_io_write8(s, dos_cpu_dx(c), (uint8_t)v);
			if (x->word_size)
			{
				dos_io_write8(s, (uint16_t)(dos_cpu_dx(c) + 1), (uint8_t)(v >> 8));
			}
		}
		do_rep(x, false);
		break;

		// clang-format off
	case 0x70: case 0x71: case 0x72: case 0x73:
	case 0x74: case 0x75: case 0x76: case 0x77:
	case 0x78: case 0x79: case 0x7a: case 0x7b:
	case 0x7c: case 0x7d: case 0x7e: case 0x7f: // Jcc
		// clang-format on
		jump_short(x, fetch_byte(x), test_condition(x, opcode));
		break;

	case 0x80:
	case 0x81:
	case 0x82:
	case 0x83: // alu rm,imm
		x->destination = read_ea(x);
		x->data = fetch(x, opcode == 0x81);
		x->source = opcode == 0x83 ? sign_extend((uint8_t)x->data) : x->data;
		x->alu_operation = mod_rm_reg(x);
		do_alu(x);
		if (x->alu_operation != 7)
		{
			write_ea_again(x, (uint16_t)x->data);
		}
		break;

	case 0x84:
	case 0x85: // TEST rm,r
		x->data = read_ea(x);
		test_op(x, (uint16_t)x->data, get_reg(x));
		break;

	case 0x86:
	case 0x87: // XCHG rm,r
		x->data = read_ea(x);
		write_ea_again(x, get_reg(x));
		set_reg(x, (uint16_t)x->data);
		break;

	case 0x88:
	case 0x89: // MOV rm,r
		effective_address(x);
		write_ea_again(x, get_reg(x));
		break;

	case 0x8a:
	case 0x8b: // MOV r,rm
		set_reg(x, read_ea(x));
		break;

	case 0x8c: // MOV rm,segreg
	{
		effective_address(x);
		x->word_size = true;
		uint32_t segment = 0;
		if (segment_register(x, mod_rm_reg(x), &segment))
		{
			write_ea_again(x, c->regs[DOS_REG_SEG + segment]);
		}
		break;
	}

	case 0x8d: // LEA
		x->address = effective_address(x);
		x->word_size = true;
		if (!x->use_memory)
		{
			undefined(x, "LEA needs a memory operand");
			break;
		}
		set_reg(x, x->address);
		break;

	case 0x8e: // MOV segreg,rm
	{
		x->word_size = true;
		x->data = read_ea(x);
		uint32_t segment = 0;
		if (!segment_register(x, mod_rm_reg(x), &segment))
		{
			break;
		}
		// An 8086 loads CS as it would any other, jumping to CS:IP; later CPUs refuse it.
		if (segment == DOS_SEG_CS && s->model < DOS_CPU_I8086)
		{
			undefined(x, "MOV CS is not allowed");
			break;
		}
		c->regs[DOS_REG_SEG + segment] = (uint16_t)x->data;
		segment_loaded(x, segment);
		break;
	}

	case 0x8f: // POP rm
		x->word_size = true;
		// Only /0 is POP; an 8086 decodes no other field, which later CPUs refuse.
		if (mod_rm_reg(x) != 0 && s->model < DOS_CPU_I8086)
		{
			undefined(x, "invalid POP rm operation");
			break;
		}
		write_ea(x, pop(x));
		break;

		// clang-format off
	case 0x90: case 0x91: case 0x92: case 0x93:
	case 0x94: case 0x95: case 0x96: case 0x97: // XCHG AX,rw
		// clang-format on
		x->data = dos_cpu_ax(c);
		dos_cpu_set_ax(c, c->regs[opcode & 7]);
		c->regs[opcode & 7] = (uint16_t)x->data;
		x->cycles = 3;
		break;

	case 0x98: // CBW
		dos_cpu_set_ax(c, sign_extend(dos_cpu_al(c)));
		break;

	case 0x99: // CWD
		dos_cpu_set_dx(c, (dos_cpu_ax(c) & 0x8000) == 0 ? 0x0000 : 0xffff);
		break;

	case 0x9a: // CALL far
		x->saved_ip = fetch_word(x);
		x->saved_cs = fetch_word(x);
		far_call(x);
		x->cycles = 28;
		break;

	case 0x9b: // WAIT
		break;

	case 0x9c: // PUSHF
		push(x, (uint16_t)((c->flags & 0x0fd7) | 0xf000));
		break;

	case 0x9d: // POPF
		c->flags = (uint16_t)(pop(x) | 2);
		break;

	case 0x9e: // SAHF
		c->flags = (uint16_t)((c->flags & 0xff02) | dos_cpu_ah(c));
		break;

	case 0x9f: // LAHF
		dos_cpu_set_ah(c, (uint8_t)(c->flags & 0xd7));
		break;

	case 0xa0:
	case 0xa1: // MOV accum,[imm]
		x->segment = DOS_SEG_DS;
		x->data = read_wb(x, fetch_word(x), DOS_SEG_DEFAULT);
		set_accum(x);
		break;

	case 0xa2:
	case 0xa3: // MOV [imm],accum
		x->segment = DOS_SEG_DS;
		write_wb(x, get_accum(x), fetch_word(x), DOS_SEG_DEFAULT);
		break;

	case 0xa4:
	case 0xa5: // MOVS
		if (c->rep == DOS_REP_NONE || dos_cpu_cx(c) != 0)
		{
			stos(x, lods(x));
		}
		do_rep(x, false);
		x->cycles = 18;
		break;

	case 0xa6:
	case 0xa7: // CMPS
		if (c->rep == DOS_REP_NONE || dos_cpu_cx(c) != 0)
		{
			x->destination = lods(x);
			x->source = lods_di(x);
			sub(x);
		}
		do_rep(x, true);
		x->cycles = 22;
		break;

	case 0xa8:
	case 0xa9: // TEST accum,imm
		x->data = fetch(x, x->word_size);
		test_op(x, get_accum(x), (uint16_t)x->data);
		break;

	case 0xaa:
	case 0xab: // STOS
		if (c->rep == DOS_REP_NONE || dos_cpu_cx(c) != 0)
		{
			stos(x, get_accum(x));
		}
		do_rep(x, false);
		x->cycles = 11;
		break;

	case 0xac:
	case 0xad: // LODS
		if (c->rep == DOS_REP_NONE || dos_cpu_cx(c) != 0)
		{
			x->data = lods(x);
			set_accum(x);
		}
		do_rep(x, false);
		x->cycles = 12;
		break;

	case 0xae:
	case 0xaf: // SCAS
		if (c->rep == DOS_REP_NONE || dos_cpu_cx(c) != 0)
		{
			x->destination = get_accum(x);
			x->source = lods_di(x);
			sub(x);
		}
		do_rep(x, true);
		x->cycles = 15;
		break;

		// clang-format off
	case 0xb0: case 0xb1: case 0xb2: case 0xb3:
	case 0xb4: case 0xb5: case 0xb6: case 0xb7: // MOV rb,imm
		// clang-format on
		dos_cpu_set_reg8(c, opcode & 7, fetch_byte(x));
		break;

		// clang-format off
	case 0xb8: case 0xb9: case 0xba: case 0xbb:
	case 0xbc: case 0xbd: case 0xbe: case 0xbf: // MOV rw,imm
		// clang-format on
		c->regs[opcode & 7] = fetch_word(x);
		break;

	case 0xc0:
	case 0xc1: // shift rm,imm8 (80186)
		x->word_size = (opcode & 1) != 0;
		x->data = read_ea(x);
		x->source = fetch_byte(x) & 0x1f;
		rotate_shift(x);
		write_ea_again(x, (uint16_t)x->data);
		break;

	case 0xc2:
	case 0xc3:
	case 0xca:
	case 0xcb: // RET
		x->saved_ip = pop(x);
		x->saved_cs = (opcode & 8) == 0 ? dos_cpu_cs(c) : pop(x);
		if (!x->word_size)
		{
			dos_cpu_set_sp(c, (uint16_t)(dos_cpu_sp(c) + fetch_word(x)));
		}
		far_jump(x);
		x->cycles = 20;
		break;

	case 0xc4:
	case 0xc5: // LES / LDS
		x->word_size = true;
		effective_address(x);
		if (far_load(x))
		{
			*mod_rm_rw(x) = x->saved_ip;
			c->regs[DOS_REG_SEG + ((opcode & 1) == 0 ? DOS_SEG_ES : DOS_SEG_DS)] = x->saved_cs;
		}
		break;

	case 0xc6:
	case 0xc7: // MOV rm,imm
		effective_address(x);
		// Only /0 is MOV; an 8086 decodes no other field, which later CPUs refuse.
		if (mod_rm_reg(x) != 0 && s->model < DOS_CPU_I8086)
		{
			(void)fetch(x, x->word_size);
			undefined(x, "invalid MOV rm,imm operation");
			break;
		}
		write_ea_again(x, fetch(x, x->word_size));
		break;

	case 0xc8: // ENTER (80186)
	{
		const uint16_t frame_size = fetch_word(x);
		const uint8_t level = fetch_byte(x) & 0x1f;
		push(x, dos_cpu_bp(c));
		const uint16_t frame = dos_cpu_sp(c);
		for (uint32_t i = 1; i < level; ++i)
		{
			dos_cpu_set_bp(c, (uint16_t)(dos_cpu_bp(c) - 2));
			push(x, read_word(x, dos_cpu_bp(c), DOS_SEG_SS));
		}
		if (level > 0)
		{
			push(x, frame);
		}
		dos_cpu_set_bp(c, frame);
		dos_cpu_set_sp(c, (uint16_t)(dos_cpu_sp(c) - frame_size));
		x->cycles = 15;
		break;
	}

	case 0xc9: // LEAVE (80186)
		dos_cpu_set_sp(c, dos_cpu_bp(c));
		dos_cpu_set_bp(c, pop(x));
		x->cycles = 8;
		break;

	case 0xcc: // INT 3
		dos_cpu_interrupt(s, DOS_INT_BREAKPOINT);
		x->cycles = 52;
		break;

	case 0xcd: // INT imm8
		dos_cpu_interrupt(s, fetch_byte(x));
		x->cycles = 51;
		break;

	case 0xce: // INTO
		if (of(x))
		{
			dos_cpu_interrupt(s, DOS_INT_OVERFLOW);
		}
		break;

	case 0xcf: // IRET
		jump(x, pop(x));
		dos_cpu_set_cs(c, pop(x));
		c->flags = (uint16_t)(pop(x) | 2);
		x->cycles = 24;
		break;

	case 0xd0:
	case 0xd1:
	case 0xd2:
	case 0xd3: // shift rm,1 / rm,CL
		x->data = read_ea(x);
		// An 8086 shifts by all of CL; from the 80186 on, by CL mod 32.
		x->source = (opcode & 2) == 0 ? 1 : (s->model >= DOS_CPU_I8086 ? dos_cpu_cl(c) : (dos_cpu_cl(c) & 0x1f));
		rotate_shift(x);
		write_ea_again(x, (uint16_t)x->data);
		break;

	case 0xd4: // AAM
		x->data = fetch_byte(x);
		if (x->data == 0)
		{
			divide_overflow(x);
			break;
		}
		dos_cpu_set_ah(c, (uint8_t)(dos_cpu_al(c) / (uint8_t)x->data));
		dos_cpu_set_al(c, (uint8_t)(dos_cpu_al(c) % (uint8_t)x->data));
		x->word_size = true;
		x->data = dos_cpu_ax(c);
		set_pzs(x);
		break;

	case 0xd5: // AAD
		x->data = fetch_byte(x);
		dos_cpu_set_al(c, (uint8_t)(dos_cpu_al(c) + dos_cpu_ah(c) * (uint8_t)x->data));
		dos_cpu_set_ah(c, 0);
		x->word_size = false;
		x->data = dos_cpu_al(c);
		set_pzs(x);
		break;

	case 0xd6: // SALC
		dos_cpu_set_al(c, (uint8_t)(cf(x) ? 0xff : 0x00));
		break;

	case 0xd7: // XLATB
		x->segment = DOS_SEG_DS;
		dos_cpu_set_al(c, read_byte(x, (uint16_t)(dos_cpu_bx(c) + dos_cpu_al(c)), DOS_SEG_DEFAULT));
		break;

		// clang-format off
	case 0xd8: case 0xd9: case 0xda: case 0xdb:
	case 0xdc: case 0xdd: case 0xde: case 0xdf: // x87 escape
		// clang-format on
		// No coprocessor: consume the operand bytes and carry on. Programs
		// that need one check for it first and pick a software path.
		effective_address(x);
		break;

	case 0xe0:
	case 0xe1:
	case 0xe2: // LOOPcc
		dos_cpu_set_cx(c, (uint16_t)(dos_cpu_cx(c) - 1));
		taken = dos_cpu_cx(c) != 0;
		if (opcode == 0xe0 && zf(x))
		{
			taken = false;
		}
		if (opcode == 0xe1 && !zf(x))
		{
			taken = false;
		}
		jump_short(x, fetch_byte(x), taken);
		break;

	case 0xe3: // JCXZ
		jump_short(x, fetch_byte(x), dos_cpu_cx(c) == 0);
		break;

	case 0xe4:
	case 0xe5: // IN imm8
	{
		const uint16_t port = fetch_byte(x);
		x->data = read_io(s, port, x->word_size);
		set_accum(x);
		x->cycles = 10;
		break;
	}

	case 0xe6:
	case 0xe7: // OUT imm8
	{
		const uint16_t port = fetch_byte(x);
		dos_io_write8(s, port, (uint8_t)get_accum(x));
		if (x->word_size)
		{
			dos_io_write8(s, (uint16_t)(port + 1), (uint8_t)(get_accum(x) >> 8));
		}
		x->cycles = 10;
		break;
	}

	case 0xe8: // CALL near
		x->data = fetch_word(x);
		call_near(x, (uint16_t)(c->ip + x->data));
		x->cycles = 19;
		break;

	case 0xe9: // JMP near
		x->data = fetch_word(x);
		jump(x, (uint16_t)(c->ip + x->data));
		x->cycles = 15;
		break;

	case 0xea: // JMP far
		x->saved_ip = fetch_word(x);
		x->saved_cs = fetch_word(x);
		far_jump(x);
		x->cycles = 15;
		break;

	case 0xeb: // JMP short
		jump_short(x, fetch_byte(x), true);
		break;

	case 0xec:
	case 0xed: // IN DX
		x->data = read_io(s, dos_cpu_dx(c), x->word_size);
		set_accum(x);
		x->cycles = 8;
		break;

	case 0xee:
	case 0xef: // OUT DX
		dos_io_write8(s, dos_cpu_dx(c), (uint8_t)get_accum(x));
		if (x->word_size)
		{
			dos_io_write8(s, (uint16_t)(dos_cpu_dx(c) + 1), (uint8_t)(get_accum(x) >> 8));
		}
		x->cycles = 8;
		break;

	case 0xf0: // LOCK
		c->prefix = true;
		x->cycles = 2;
		break;

	case 0xf2: // REPNZ
	case 0xf3: // REPZ
		c->rep = opcode == 0xf2 ? DOS_REP_NZ : DOS_REP_Z;
		c->prefix = true;
		x->cycles = 2;
		break;

	case 0xf4: // HLT
		c->halted = true;
		x->cycles = 2;
		break;

	case 0xf5: // CMC
		c->flags ^= DOS_FLAG_CF;
		break;

	case 0xf6:
	case 0xf7: // group 3
		x->data = read_ea(x);
		switch (mod_rm_reg(x))
		{
		case 0:
		case 1: // TEST rm,imm
			test_op(x, (uint16_t)x->data, fetch(x, x->word_size));
			break;
		case 2: // NOT
			write_ea_again(x, (uint16_t)~x->data);
			break;
		case 3: // NEG
			x->source = x->data;
			x->destination = 0;
			sub(x);
			write_ea_again(x, (uint16_t)x->data);
			break;
		case 4:
		case 5: // MUL / IMUL
			x->source = x->data;
			x->destination = get_accum(x);
			x->data = x->destination;
			set_sf(x);
			set_pf(x);
			x->data *= x->source;
			dos_cpu_set_ax(c, (uint16_t)x->data);
			if (!x->word_size)
			{
				if (mod_rm_reg(x) == 4)
				{
					set_cf(x, dos_cpu_ah(c) != 0);
				}
				else
				{
					if ((x->source & 0x80) != 0)
					{
						dos_cpu_set_ah(c, (uint8_t)(dos_cpu_ah(c) - (uint8_t)x->destination));
					}
					if ((x->destination & 0x80) != 0)
					{
						dos_cpu_set_ah(c, (uint8_t)(dos_cpu_ah(c) - (uint8_t)x->source));
					}
					set_cf(x, dos_cpu_ah(c) != ((dos_cpu_al(c) & 0x80) == 0 ? 0 : 0xff));
				}
			}
			else
			{
				dos_cpu_set_dx(c, (uint16_t)(x->data >> 16));
				if (mod_rm_reg(x) == 4)
				{
					x->data |= dos_cpu_dx(c);
					set_cf(x, dos_cpu_dx(c) != 0);
				}
				else
				{
					if ((x->source & 0x8000) != 0)
					{
						dos_cpu_set_dx(c, (uint16_t)(dos_cpu_dx(c) - x->destination));
					}
					if ((x->destination & 0x8000) != 0)
					{
						dos_cpu_set_dx(c, (uint16_t)(dos_cpu_dx(c) - x->source));
					}
					x->data |= dos_cpu_dx(c);
					set_cf(x, dos_cpu_dx(c) != ((dos_cpu_ax(c) & 0x8000) == 0 ? 0 : 0xffff));
				}
			}
			set_zf(x);
			set_of(x, cf(x));
			x->cycles += 70;
			break;
		default: // DIV / IDIV
			divide(x, (uint16_t)x->data, mod_rm_reg(x) == 7);
			x->cycles += 80;
			break;
		}
		break;

	case 0xf8:
	case 0xf9: // CLC / STC
		set_cf(x, x->word_size);
		break;

	case 0xfa:
	case 0xfb: // CLI / STI
		if (x->word_size && !dos_cpu_if(c))
		{
			c->interrupt_shadow = true;
		}
		set_if(x, x->word_size);
		break;

	case 0xfc:
	case 0xfd: // CLD / STD
		set_df(x, x->word_size);
		break;

	case 0xfe:
	case 0xff: // group 4/5
		effective_address(x);
		if (opcode == 0xfe && mod_rm_reg(x) > 1)
		{
			undefined(x, "invalid group 4 operation");
			break;
		}
		switch (mod_rm_reg(x))
		{
		case 0:
		case 1: // INC / DEC rm
			x->destination = read_ea_again(x);
			write_ea_again(x, inc_dec(x, mod_rm_reg(x) != 0));
			break;
		case 2: // CALL rm
			call_near(x, read_ea_again(x));
			x->cycles = 21;
			break;
		case 3: // CALL far [rm]
			if (far_load(x))
			{
				far_call(x);
			}
			x->cycles = 37;
			break;
		case 4: // JMP rm
			jump(x, read_ea_again(x));
			x->cycles = 18;
			break;
		case 5: // JMP far [rm]
			if (far_load(x))
			{
				far_jump(x);
			}
			x->cycles = 24;
			break;
		case 6: // PUSH rm
			push(x, read_ea_again(x));
			x->cycles = 16;
			break;
		default: undefined(x, "invalid group 5 operation"); break;
		}
		break;

	case 0x0f: // 80286/80386 two-byte opcodes
	{
		const uint8_t second = fetch_byte(x);
		x->word_size = true;
		switch (second)
		{
		case 0x01:
			effective_address(x);
			if (mod_rm_reg(x) == 4)
			{
				write_ea_again(x, 0); // SMSW: real mode, no PE
			}
			else
			{
				undefined(x, "unsupported 0F 01 operation");
			}
			break;

			// clang-format off
		case 0x80: case 0x81: case 0x82: case 0x83:
		case 0x84: case 0x85: case 0x86: case 0x87:
		case 0x88: case 0x89: case 0x8a: case 0x8b:
		case 0x8c: case 0x8d: case 0x8e: case 0x8f: // near Jcc
			// clang-format on
			{
				// An 8086 has no near conditional jump, so a compiler had to
				// branch over a near JMP. A 386 does, and 16-bit code built
				// for one is full of them.
				const uint16_t rel = fetch_word(x);
				if (test_condition(x, second))
				{
					jump(x, (uint16_t)(c->ip + rel));
					x->cycles += 12;
				}
				break;
			}

			// clang-format off
		case 0x90: case 0x91: case 0x92: case 0x93:
		case 0x94: case 0x95: case 0x96: case 0x97:
		case 0x98: case 0x99: case 0x9a: case 0x9b:
		case 0x9c: case 0x9d: case 0x9e: case 0x9f: // SETcc rm8
			// clang-format on
			x->word_size = false;
			effective_address(x);
			write_ea_again(x, test_condition(x, second) ? 1 : 0);
			break;

		case 0xa0: push(x, dos_cpu_fs(c)); break;
		case 0xa1:
			dos_cpu_set_fs(c, pop(x));
			segment_loaded(x, DOS_SEG_FS);
			break;
		case 0xa8: push(x, dos_cpu_gs(c)); break;
		case 0xa9:
			dos_cpu_set_gs(c, pop(x));
			segment_loaded(x, DOS_SEG_GS);
			break;

		case 0xa3:
		case 0xab:
		case 0xb3:
		case 0xbb: // BT/BTS/BTR/BTC rm,r
			effective_address(x);
			bit_operation(x, (second >> 3) & 3, (int16_t)get_reg(x));
			break;

		case 0xba: // BT/BTS/BTR/BTC rm,imm8
		{
			effective_address(x);
			const uint32_t operation_bits = mod_rm_reg(x);
			const uint8_t bit = fetch_byte(x);
			if (operation_bits < 4)
			{
				undefined(x, "invalid 0F BA operation");
			}
			else
			{
				bit_operation(x, operation_bits - 4, bit);
			}
			break;
		}

		case 0xa4:
		case 0xa5:
		case 0xac:
		case 0xad: // SHLD/SHRD
		{
			effective_address(x);
			const uint16_t other = get_reg(x);
			const uint32_t count = (second & 1) == 0 ? fetch_byte(x) : dos_cpu_cl(c);
			shift_double(x, second < 0xac, other, count);
			break;
		}

		case 0xaf: // IMUL r,rm
		{
			x->data = read_ea(x);
			const int32_t r = (int32_t)(int16_t)get_reg(x) * (int32_t)(int16_t)(uint16_t)x->data;
			set_reg(x, (uint16_t)r);
			const bool overflow = r != (int16_t)r;
			set_cf(x, overflow);
			set_of(x, overflow);
			x->cycles += 20;
			break;
		}

		case 0xb2:
		case 0xb4:
		case 0xb5: // LSS/LFS/LGS
		{
			effective_address(x);
			if (!far_load(x))
			{
				break;
			}
			*mod_rm_rw(x) = x->saved_ip;
			const uint32_t which = second == 0xb2 ? DOS_SEG_SS : (second == 0xb4 ? DOS_SEG_FS : DOS_SEG_GS);
			c->regs[DOS_REG_SEG + which] = x->saved_cs;
			break;
		}

		case 0xb6:
		case 0xb7: // MOVZX
		case 0xbe:
		case 0xbf: // MOVSX
		{
			x->word_size = (second & 1) != 0;
			const uint16_t value = read_ea(x);
			x->word_size = true;
			set_reg(x, (second & 1) != 0 || second < 0xbe ? value : sign_extend((uint8_t)value));
			x->cycles += 3;
			break;
		}

		case 0xbc:
		case 0xbd: // BSF/BSR
		{
			const uint16_t value = (uint16_t)read_ea(x);
			dos_cpu_set_flag(c, DOS_FLAG_ZF, value == 0);
			if (value != 0)
			{
				// The lowest set bit, or the highest.
				uint32_t bit = second == 0xbc ? 0 : 15;
				while (((value >> bit) & 1) == 0)
				{
					bit = second == 0xbc ? bit + 1 : bit - 1;
				}
				set_reg(x, (uint16_t)bit);
			}
			x->cycles += 10;
			break;
		}

		default: undefined(x, "unsupported 0F opcode"); break;
		}
		break;
	}

	default:
		if (opcode == DOS_CALLBACK_OPCODE)
		{
			dos_machine_callback(s, fetch_byte(x));
			x->cycles = 2;
		}
		else
		{
			undefined(x, "invalid opcode");
		}
		break;
	}
}

void dos_cpu_reset(dos_cpu_state* c)
{
	*c = (dos_cpu_state){.flags = 0x0202, .segment_override = DOS_SEG_NONE};
}

void dos_cpu_interrupt(dos_machine* s, uint8_t vector)
{
	dos_cpu_state* c = &s->cpu;
	push16(s, c->flags);
	push16(s, dos_cpu_cs(c));
	push16(s, c->ip);
	dos_cpu_set_flag(c, DOS_FLAG_IF | DOS_FLAG_TF, false);
	dos_cpu_set_cs(c, dos_mem_read16(s, (uint32_t)vector * 4 + 2));
	c->ip = dos_mem_read16(s, (uint32_t)vector * 4);
	c->halted = false;
	c->repeating = false;
	c->prefix = false;
	c->interrupted = true;
}

void dos_cpu_set_iret_flag(dos_machine* s, uint16_t mask, bool on)
{
	// Inside one of our stubs the stack still holds IP, CS then FLAGS, so the
	// flags an IRET will restore are four bytes above SP.
	const dos_cpu_state* c = &s->cpu;
	const uint32_t address = (((uint32_t)dos_cpu_ss(c) << 4) + (uint16_t)(dos_cpu_sp(c) + 4)) & 0xfffff;
	const uint16_t flags = dos_mem_read16(s, address);
	dos_mem_write16(s, address, (uint16_t)(on ? (flags | mask) : (flags & ~mask)));
}

uint32_t dos_cpu_step(dos_machine* s)
{
	dos_cpu_state* c = &s->cpu;

	// Hardware interrupts are taken between instructions, never inside a
	// prefix sequence or in the shadow of an STI or a load of SS, but they
	// may interrupt a REP. Nothing is requested almost all of the time,
	// which is worth knowing before asking which.
	const bool starting = !c->prefix && !c->repeating;
	uint8_t vector = 0;
	if (!c->prefix && !c->interrupt_shadow && dos_cpu_if(c) && (s->pic.master.irr | s->pic.slave.irr) != 0 &&
	    dos_pic_pending_vector(s, &vector))
	{
		dos_pic_acknowledge(s, vector);
		if (c->repeating)
		{
			// A REP is resumed, not abandoned: the return address points at
			// the prefix, so the instruction restarts with whatever CX is
			// left. Getting this wrong silently truncates block moves.
			c->ip = c->instruction_ip;
			c->repeating = false;
		}
		dos_cpu_interrupt(s, vector);
		return 61;
	}

	if (c->halted)
	{
		return 8;
	}

	// The shadow covers one instruction, which this one is.
	if (starting)
	{
		c->interrupt_shadow = false;
	}
	const bool trace = dos_cpu_tf(c);
	c->interrupted = false;
	x86 x = {.s = s, .c = c, .segment = DOS_SEG_DS, .cycles = 4};
	execute(&x);
	c->cycles += x.cycles;
	++c->instructions;

	// With TF set as an instruction starts, INT 1 follows it: after each
	// repetition of a string instruction, but not after a prefix, a load of
	// SS, or an instruction whose own interrupt has already cleared TF.
	if (trace && !c->prefix && !x.trap_shadow && !c->interrupted && !dos_machine_faulted(s))
	{
		if (c->repeating)
		{
			c->ip = c->instruction_ip;
			c->repeating = false;
		}
		dos_cpu_interrupt(s, DOS_INT_SINGLE_STEP);
		x.cycles += 50;
		c->cycles += 50;
	}
	return x.cycles;
}
