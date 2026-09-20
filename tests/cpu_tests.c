/* libdos by Zac Walker
 *
 * The processor: arithmetic and its flags, string instructions and the stack; the 80186's additions and the 80386's
 * instructions a 16-bit program built with -3 contains; the processor models; encodings that name nothing; BOUND's
 * fault, single-stepping and the interrupt shadows; a hooked vector, the timer's IRQ 0, its one-shot mode and the
 * cascaded interrupt controllers. */

#include "machine-state.h"

#include "suites.h"
#include "support.h"

#include <string.h>

static void run_code(dos_machine* m, dd_view_u8 code, uint32_t steps)
{
	dos_test_load_code(m, code);
	dos_test_step(m, steps);
}

static void test_arithmetic(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	const dos_cpu_state* c = &m->cpu;

	/* add ax,bx: mov ax,1234h / mov bx,1111h / add ax,bx */
	static const uint8_t add[] = {0xb8, 0x34, 0x12, 0xbb, 0x11, 0x11, 0x01, 0xd8};
	run_code(m, dd_view_of(add, sizeof add), 3);
	DD_EXPECT_EQ_U64(t, 0x2345, dos_cpu_ax(c));

	/* add al,1 sets zero, carry and auxiliary carry: mov al,0FFh / add al,1 */
	static const uint8_t carry[] = {0xb0, 0xff, 0x04, 0x01};
	run_code(m, dd_view_of(carry, sizeof carry), 2);
	DD_EXPECT_EQ_U64(t, 0x00, dos_cpu_al(c));
	DD_EXPECT(t, dos_cpu_cf(c) && dos_cpu_zf(c) && (c->flags & DOS_FLAG_AF) != 0);

	/* sub ax,1 overflows and clears the sign: mov ax,8000h / sub ax,1 */
	static const uint8_t overflow[] = {0xb8, 0x00, 0x80, 0x2d, 0x01, 0x00};
	run_code(m, dd_view_of(overflow, sizeof overflow), 2);
	DD_EXPECT_EQ_U64(t, 0x7fff, dos_cpu_ax(c));
	DD_EXPECT(t, dos_cpu_of(c) && !dos_cpu_sf(c));

	/* mul bx gives DX:AX = 0001:FFFE: mov ax,0FFFFh / mov bx,2 / mul bx */
	static const uint8_t mul[] = {0xb8, 0xff, 0xff, 0xbb, 0x02, 0x00, 0xf7, 0xe3};
	run_code(m, dd_view_of(mul, sizeof mul), 3);
	DD_EXPECT_EQ_U64(t, 0xfffe, dos_cpu_ax(c));
	DD_EXPECT_EQ_U64(t, 0x0001, dos_cpu_dx(c));

	/* idiv's quotient and remainder: mov ax,000Ah / cwd / mov bx,3 / idiv bx */
	static const uint8_t idiv[] = {0xb8, 0x0a, 0x00, 0x99, 0xbb, 0x03, 0x00, 0xf7, 0xfb};
	run_code(m, dd_view_of(idiv, sizeof idiv), 4);
	DD_EXPECT_EQ_U64(t, 3, dos_cpu_ax(c));
	DD_EXPECT_EQ_U64(t, 1, dos_cpu_dx(c));

	/* idiv bl with AX = -10 and BL = 3: AL = -3, AH = -1. */
	static const uint8_t negative_idiv[] = {0xb8, 0xf6, 0xff, 0xb3, 0x03, 0xf6, 0xfb};
	run_code(m, dd_view_of(negative_idiv, sizeof negative_idiv), 3);
	DD_EXPECT_EQ_U64(t, 0xfffd, dos_cpu_ax(c));

	/* rep stosb fills four bytes and stops: mov cx,4 / mov al,55h / mov di,1000h / cld / rep stosb */
	static const uint8_t stosb[] = {0xb9, 0x04, 0x00, 0xb0, 0x55, 0xbf, 0x00, 0x10, 0xfc, 0xf3, 0xaa};
	run_code(m, dd_view_of(stosb, sizeof stosb), 9);
	DD_EXPECT_EQ_U64(t, 0x55, m->memory[0x21000]);
	DD_EXPECT_EQ_U64(t, 0x55, m->memory[0x21003]);
	DD_EXPECT_EQ_U64(t, 0x00, m->memory[0x21004]);
	DD_EXPECT_EQ_U64(t, 0, dos_cpu_cx(c));

	/* pusha / popa restores AX (80186) */
	static const uint8_t pusha[] = {0xb8, 0x11, 0x11, 0x60, 0xb8, 0x22, 0x22, 0x61};
	run_code(m, dd_view_of(pusha, sizeof pusha), 4);
	DD_EXPECT_EQ_U64(t, 0x1111, dos_cpu_ax(c));

	/* shl ax,imm8 (80186): mov ax,4 / shl ax,3 */
	static const uint8_t shl[] = {0xb8, 0x04, 0x00, 0xc1, 0xe0, 0x03};
	run_code(m, dd_view_of(shl, sizeof shl), 2);
	DD_EXPECT_EQ_U64(t, 32, dos_cpu_ax(c));

	/* sar keeps the sign: mov ax,0FFFFh / sar ax,1 */
	static const uint8_t sar[] = {0xb8, 0xff, 0xff, 0xd1, 0xf8};
	run_code(m, dd_view_of(sar, sizeof sar), 2);
	DD_EXPECT_EQ_U64(t, 0xffff, dos_cpu_ax(c));

	/* call and ret through the stack: call, mov ax,2, ret */
	static const uint8_t call[] = {0xe8, 0x03, 0x00, 0xb8, 0x01, 0x00, 0xb8, 0x02, 0x00, 0xc3};
	run_code(m, dd_view_of(call, sizeof call), 3);
	DD_EXPECT_EQ_U64(t, 3, c->ip);
	DD_EXPECT_EQ_U64(t, 2, dos_cpu_ax(c));

	/* les bx,[si] loads both halves */
	static const uint8_t les[] = {0xbe, 0x00, 0x20, 0xc4, 0x1c};
	dos_test_load_code(m, dd_view_of(les, sizeof les));
	m->memory[0x22000] = 0x34;
	m->memory[0x22001] = 0x12;
	m->memory[0x22002] = 0x00;
	m->memory[0x22003] = 0xb8;
	dos_test_step(m, 2);
	DD_EXPECT_EQ_U64(t, 0x1234, dos_cpu_bx(c));
	DD_EXPECT_EQ_U64(t, 0xb800, dos_cpu_es(c));
	dos_test_machine_free(t, m);
}

static void test_signed_multiply(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	static const struct
	{
		uint16_t ax;
		uint16_t low;
		uint16_t high;
		uint8_t opcode;
		bool overflow;
	} cases[] = {
		{0x00fd, 0xfffa, 0, 0xf6, false},
		{100, 200, 0, 0xf6, true},
		{2, 4, 0, 0xf7, false},
		{30000, 60000, 0, 0xf7, true},
	};
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
	{
		const uint8_t code[] = {cases[i].opcode, 0xeb}; /* imul bl or bx */
		dos_test_load_code(m, dd_view_of(code, sizeof code));
		dos_cpu_set_ax(&m->cpu, cases[i].ax);
		dos_cpu_set_bx(&m->cpu, 2);
		dos_test_step(m, 1);
		DD_EXPECT_EQ_U64(t, cases[i].low, dos_cpu_ax(&m->cpu));
		DD_EXPECT_EQ_U64(t, cases[i].high, dos_cpu_dx(&m->cpu));
		DD_EXPECT(t, dos_cpu_cf(&m->cpu) == cases[i].overflow && dos_cpu_of(&m->cpu) == cases[i].overflow);
	}
	dos_test_machine_free(t, m);
}

static void test_divide_fault(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	static const struct
	{
		uint16_t ax, dx, bx;
		uint8_t opcode, operand;
	} cases[] = {
		{0x0100, 0x2468, 1, 0xf6, 0xf3},      /* byte DIV quotient does not fit AL */
		{0xabcd, 0x1234, 0, 0xf7, 0xf3},      /* word DIV by zero */
		{0x0000, 0x8000, 0xffff, 0xf7, 0xfb}, /* word IDIV, INT32_MIN / -1 */
	};
	dos_mem_write16(m, 0, 0x10);
	dos_mem_write16(m, 2, 0x4000);
	static const dos_cpu_model models[] = {DOS_CPU_I8086, DOS_CPU_I80186, DOS_CPU_I386};
	for (size_t j = 0; j < sizeof models / sizeof models[0]; ++j)
	{
		m->model = models[j];
		for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i)
		{
			const uint8_t code[] = {0x26, cases[i].opcode, cases[i].operand}; /* ES prefix */
			dos_test_load_code(m, dd_view_of(code, sizeof code));
			dos_cpu_set_ax(&m->cpu, cases[i].ax);
			dos_cpu_set_dx(&m->cpu, cases[i].dx);
			dos_cpu_set_bx(&m->cpu, cases[i].bx);
			dos_test_step(m, 2);
			DD_EXPECT_EQ_U64(t, 0x4000, dos_cpu_cs(&m->cpu));
			DD_EXPECT_EQ_U64(t, 0x10, m->cpu.ip);
			DD_EXPECT_EQ_U64(t, cases[i].ax, dos_cpu_ax(&m->cpu));
			DD_EXPECT_EQ_U64(t, cases[i].dx, dos_cpu_dx(&m->cpu));
			DD_EXPECT_EQ_U64(t, models[j] == DOS_CPU_I386 ? 0 : sizeof code,
			                 dos_read16(m, dos_cpu_ss(&m->cpu), dos_cpu_sp(&m->cpu)));
		}
	}
	dos_test_machine_free(t, m);
}

/* The 80386 instructions a 16-bit program built with -3 actually contains. */
static void test_i386(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	const dos_cpu_state* c = &m->cpu;

	/* A near jcc is taken: xor ax,ax / je near +3 / mov ax,2222h / mov ax,1111h */
	static const uint8_t near_jcc[] = {0x31, 0xc0, 0x0f, 0x84, 0x03, 0x00, 0xb8, 0x22, 0x22, 0xb8, 0x11, 0x11};
	run_code(m, dd_view_of(near_jcc, sizeof near_jcc), 3);
	DD_EXPECT_EQ_U64(t, 0x1111, dos_cpu_ax(c));

	/* sete and setne: mov ax,5 / cmp ax,5 / sete bl / setne bh */
	static const uint8_t setcc[] = {0xb8, 0x05, 0x00, 0x3d, 0x05, 0x00, 0x0f, 0x94, 0xc3, 0x0f, 0x95, 0xc7};
	run_code(m, dd_view_of(setcc, sizeof setcc), 4);
	DD_EXPECT_EQ_U64(t, 1, dos_cpu_bl(c));
	DD_EXPECT_EQ_U64(t, 0, dos_cpu_bh(c));

	/* movzx zero extends and movsx sign extends: mov bl,0FFh / movzx ax,bl / movsx cx,bl */
	static const uint8_t extend[] = {0xb3, 0xff, 0x0f, 0xb6, 0xc3, 0x0f, 0xbe, 0xcb};
	run_code(m, dd_view_of(extend, sizeof extend), 3);
	DD_EXPECT_EQ_U64(t, 0x00ff, dos_cpu_ax(c));
	DD_EXPECT_EQ_U64(t, 0xffff, dos_cpu_cx(c));

	/* bts sets the bit and reports the old one, and bt reads it back: mov ax,0 / bts ax,5 / bt ax,5 */
	static const uint8_t bits[] = {0xb8, 0x00, 0x00, 0x0f, 0xba, 0xe8, 0x05, 0x0f, 0xba, 0xe0, 0x05};
	run_code(m, dd_view_of(bits, sizeof bits), 2);
	DD_EXPECT_EQ_U64(t, 0x0020, dos_cpu_ax(c));
	DD_EXPECT(t, !dos_cpu_cf(c));
	dos_test_step(m, 1);
	DD_EXPECT(t, dos_cpu_cf(c));

	/* bsf finds the low bit and bsr the high one: mov ax,0100h / bsf bx,ax / bsr cx,ax */
	static const uint8_t scan[] = {0xb8, 0x00, 0x01, 0x0f, 0xbc, 0xd8, 0x0f, 0xbd, 0xc8};
	run_code(m, dd_view_of(scan, sizeof scan), 3);
	DD_EXPECT_EQ_U64(t, 8, dos_cpu_bx(c));
	DD_EXPECT_EQ_U64(t, 8, dos_cpu_cx(c));

	/* shld: mov ax,1234h / mov bx,5678h / shld ax,bx,4 */
	static const uint8_t shld[] = {0xb8, 0x34, 0x12, 0xbb, 0x78, 0x56, 0x0f, 0xa4, 0xd8, 0x04};
	run_code(m, dd_view_of(shld, sizeof shld), 3);
	DD_EXPECT_EQ_U64(t, 0x2345, dos_cpu_ax(c));

	/* shrd: mov ax,1234h / mov bx,5678h / shrd ax,bx,4 */
	static const uint8_t shrd[] = {0xb8, 0x34, 0x12, 0xbb, 0x78, 0x56, 0x0f, 0xac, 0xd8, 0x04};
	run_code(m, dd_view_of(shrd, sizeof shrd), 3);
	DD_EXPECT_EQ_U64(t, 0x8123, dos_cpu_ax(c));

	/* imul r16,rm16: mov ax,5 / mov bx,-3 / imul ax,bx */
	static const uint8_t imul[] = {0xb8, 0x05, 0x00, 0xbb, 0xfd, 0xff, 0x0f, 0xaf, 0xc3};
	run_code(m, dd_view_of(imul, sizeof imul), 3);
	DD_EXPECT_EQ_U64(t, 0xfff1, dos_cpu_ax(c));

	/* lfs loads both halves, and the fs override reads through it: mov si,2000h / lfs bx,[si] / mov al,fs:[0010h]. The
	   fs prefix is a step of its own. */
	static const uint8_t lfs[] = {0xbe, 0x00, 0x20, 0x0f, 0xb4, 0x1c, 0x64, 0xa0, 0x10, 0x00};
	dos_test_load_code(m, dd_view_of(lfs, sizeof lfs));
	m->memory[0x22000] = 0x34;
	m->memory[0x22001] = 0x12;
	m->memory[0x22002] = 0x00;
	m->memory[0x22003] = 0x30;
	m->memory[0x30010] = 0x5a;
	dos_test_step(m, 4);
	DD_EXPECT_EQ_U64(t, 0x1234, dos_cpu_bx(c));
	DD_EXPECT_EQ_U64(t, 0x3000, dos_cpu_fs(c));
	DD_EXPECT_EQ_U64(t, 0x5a, dos_cpu_al(c));

	/* mov fs,ax, and push fs / pop gs: mov ax,4321h / mov fs,ax / push fs / pop gs */
	static const uint8_t segments[] = {0xb8, 0x21, 0x43, 0x8e, 0xe0, 0x0f, 0xa0, 0x0f, 0xa9};
	run_code(m, dd_view_of(segments, sizeof segments), 4);
	DD_EXPECT_EQ_U64(t, 0x4321, dos_cpu_fs(c));
	DD_EXPECT_EQ_U64(t, 0x4321, dos_cpu_gs(c));
	dos_test_machine_free(t, m);
}

/* ADC and SBB take the carry in as part of the sum, not as a change to the operand, so AF and OF come out as the
   processor's do. */
static void test_carry_in(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	const dos_cpu_state* c = &m->cpu;

	/* mov al,7Fh / stc / adc al,0FFh: 7Fh + FFh + 1 = 17Fh, a carry out of the low nibble and no signed overflow. */
	static const uint8_t adc[] = {0xb0, 0x7f, 0xf9, 0x14, 0xff};
	run_code(m, dd_view_of(adc, sizeof adc), 3);
	DD_EXPECT_EQ_U64(t, 0x7f, dos_cpu_al(c));
	DD_EXPECT(t, dos_cpu_cf(c) && (c->flags & DOS_FLAG_AF) != 0 && !dos_cpu_of(c));

	/* mov al,80h / stc / sbb al,7Fh: -128 - 127 - 1 overflows to 0, with a borrow out of the low nibble. */
	static const uint8_t sbb[] = {0xb0, 0x80, 0xf9, 0x1c, 0x7f};
	run_code(m, dd_view_of(sbb, sizeof sbb), 3);
	DD_EXPECT_EQ_U64(t, 0x00, dos_cpu_al(c));
	DD_EXPECT(t, !dos_cpu_cf(c) && dos_cpu_zf(c) && dos_cpu_of(c) && (c->flags & DOS_FLAG_AF) != 0);
	dos_test_machine_free(t, m);
}

/* Encodings that name nothing: a later processor refuses them, which here leaves the machine as it was and carries on;
   an 8086 loads CS from MOV CS as it would any segment register. */
static void test_invalid_encodings(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	const dos_cpu_state* c = &m->cpu;

	/* mov ax,1234h / les ax,bx / mov cs,ax / call far bx / fe /2 al / lea ax,bx / nop */
	static const uint8_t code[] = {0xb8, 0x34, 0x12, 0xc4, 0xc3, 0x8e, 0xc8, 0xff, 0xdb, 0xfe, 0xd0, 0x8d, 0xc3, 0x90};
	run_code(m, dd_view_of(code, sizeof code), 7);
	DD_EXPECT(t, !dos_machine_faulted(m));
	DD_EXPECT_EQ_U64(t, 0x2000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 0x2000, dos_cpu_es(c));
	DD_EXPECT_EQ_U64(t, 0x1234, dos_cpu_ax(c));
	DD_EXPECT_EQ_U64(t, sizeof code, c->ip);
	DD_EXPECT_EQ_U64(t, 0xfffe, dos_cpu_sp(c));
	dos_test_machine_free(t, m);

	m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_machine_set_cpu_model(m, DOS_CPU_I8086);
	static const uint8_t mov_cs[] = {0xb8, 0x00, 0x30, 0x8e, 0xc8};
	run_code(m, dd_view_of(mov_cs, sizeof mov_cs), 2);
	DD_EXPECT(t, !dos_machine_faulted(m));
	DD_EXPECT_EQ_U64(t, 0x3000, dos_cpu_cs(&m->cpu));
	dos_test_machine_free(t, m);
}

/* A failed BOUND is a fault: the address it pushes is the BOUND's own, prefixes included, so the handler can run it
   again. One with a register operand does nothing. */
static void test_bound(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	const dos_cpu_state* c = &m->cpu;
	dos_mem_write16(m, DOS_INT_BOUND * 4, 0x10);
	dos_mem_write16(m, DOS_INT_BOUND * 4 + 2, 0x4000);

	/* bound bx,ax / mov si,2000h / mov bx,5 / es: bound bx,[si], with the bounds 0 to 3 */
	static const uint8_t code[] = {0x62, 0xd8, 0xbe, 0x00, 0x20, 0xbb, 0x05, 0x00, 0x26, 0x62, 0x1c};
	dos_test_load_code(m, dd_view_of(code, sizeof code));
	dos_mem_write16(m, 0x22000, 0);
	dos_mem_write16(m, 0x22002, 3);
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, 0x2000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 2, c->ip);
	dos_test_step(m, 4);
	DD_EXPECT_EQ_U64(t, 0x4000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 0x10, c->ip);
	DD_EXPECT_EQ_U64(t, 8, dos_read16(m, dos_cpu_ss(c), dos_cpu_sp(c)));
	dos_test_machine_free(t, m);
}

/* Single-stepping: with TF set as an instruction starts, INT 1 follows it, pushing the next instruction's address. The
   POPF that sets TF is not trapped, nor is a load of SS, whose shadow covers the instruction after it. */
static void test_single_step(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	const dos_cpu_state* c = &m->cpu;
	dos_mem_write16(m, DOS_INT_SINGLE_STEP * 4, 0x10);
	dos_mem_write16(m, DOS_INT_SINGLE_STEP * 4 + 2, 0x4000);

	/* pushf / pop ax / or ah,1 / push ax / popf / nop / nop */
	static const uint8_t trace[] = {0x9c, 0x58, 0x80, 0xcc, 0x01, 0x50, 0x9d, 0x90, 0x90};
	run_code(m, dd_view_of(trace, sizeof trace), 5);
	DD_EXPECT_EQ_U64(t, 0x2000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 7, c->ip);
	DD_EXPECT(t, dos_cpu_tf(c));
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, 0x4000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 0x10, c->ip);
	DD_EXPECT_EQ_U64(t, 8, dos_read16(m, dos_cpu_ss(c), dos_cpu_sp(c)));
	DD_EXPECT(t, !dos_cpu_tf(c));
	DD_EXPECT(t, (dos_read16(m, dos_cpu_ss(c), (uint16_t)(dos_cpu_sp(c) + 4)) & DOS_FLAG_TF) != 0);

	/* mov ss,ax / nop / nop, traced: the trap comes after the nop. */
	static const uint8_t shadow[] = {0x8e, 0xd0, 0x90, 0x90};
	dos_test_load_code(m, dd_view_of(shadow, sizeof shadow));
	dos_cpu_set_ax(&m->cpu, 0x3000);
	m->cpu.flags |= DOS_FLAG_TF;
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, 0x2000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 2, c->ip);
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, 0x4000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 3, dos_read16(m, dos_cpu_ss(c), dos_cpu_sp(c)));
	dos_test_machine_free(t, m);
}

/* A hardware interrupt waits out the instruction after an STI that turns interrupts on, and after a load of SS. */
static void test_interrupt_shadow(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	const dos_cpu_state* c = &m->cpu;
	dos_mem_write16(m, 0x08 * 4, 0x10);
	dos_mem_write16(m, 0x08 * 4 + 2, 0x4000);
	m->memory[0x40010] = 0xcf; /* iret */

	/* sti / nop / nop, with IRQ 0 waiting */
	static const uint8_t sti[] = {0xfb, 0x90, 0x90};
	dos_test_load_code(m, dd_view_of(sti, sizeof sti));
	m->cpu.flags &= (uint16_t)~DOS_FLAG_IF;
	m->pic.master.imr = 0xfe;
	m->pic.master.isr = 0;
	dos_pic_raise(m, 0);
	dos_test_step(m, 2);
	DD_EXPECT_EQ_U64(t, 0x2000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 2, c->ip);
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, 0x4000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 2, dos_read16(m, dos_cpu_ss(c), dos_cpu_sp(c)));

	/* mov ss,ax / mov sp,1000h / nop, with interrupts on and IRQ 0 raised during the mov ss: the interrupt comes after the
	   mov sp. */
	static const uint8_t stack[] = {0x8e, 0xd0, 0xbc, 0x00, 0x10, 0x90};
	dos_test_load_code(m, dd_view_of(stack, sizeof stack));
	dos_cpu_set_ax(&m->cpu, 0x3800);
	m->pic.master.isr = 0;
	dos_test_step(m, 1);
	dos_pic_raise(m, 0);
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, 0x2000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 0x1000, dos_cpu_sp(c));
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, 0x4000, dos_cpu_cs(c));
	DD_EXPECT_EQ_U64(t, 0x3800, dos_cpu_ss(c));
	DD_EXPECT_EQ_U64(t, 0x0ffa, dos_cpu_sp(c));
	dos_test_machine_free(t, m);
}

/* The processor models: the 8086 ones stop at an instruction an 8088 does not have, and behave like an 8086 where it
   differs. */
static void test_models(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}

	/* An 8086 stops at PUSHA. */
	dos_machine_set_cpu_model(m, DOS_CPU_I8086_STRICT);
	static const uint8_t pusha[] = {0x60};
	run_code(m, dd_view_of(pusha, sizeof pusha), 1);
	DD_EXPECT(t, dos_machine_faulted(m));
	DD_EXPECT(t, dos_test_contains(dd_string_cstr(dos_machine_error(m)->text), "60h"));
	dos_test_machine_free(t, m);

	/* The strict model stops at a coprocessor instruction: fld1. */
	m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_machine_set_cpu_model(m, DOS_CPU_I8086_STRICT);
	static const uint8_t escape[] = {0xd9, 0xe8};
	run_code(m, dd_view_of(escape, sizeof escape), 1);
	DD_EXPECT(t, dos_machine_faulted(m));
	dos_test_machine_free(t, m);

	/* A plain 8086 executes an escape as a no-op. */
	m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_machine_set_cpu_model(m, DOS_CPU_I8086);
	static const uint8_t escape_nop[] = {0xd9, 0xe8, 0x90};
	run_code(m, dd_view_of(escape_nop, sizeof escape_nop), 2);
	DD_EXPECT(t, !dos_machine_faulted(m));
	dos_test_machine_free(t, m);

	/* An 8086 pushes SP after the decrement and shifts by all of CL; a 386 pushes SP as it was and shifts by CL mod 32:
	   push sp / pop ax / mov cl,21h / mov bx,1 / shl bx,cl. Neither stops. */
	static const dos_cpu_model models[] = {DOS_CPU_I8086, DOS_CPU_I386};
	static const uint8_t push_shift[] = {0x54, 0x58, 0xb1, 0x21, 0xbb, 0x01, 0x00, 0xd3, 0xe3};
	for (size_t i = 0; i < sizeof models / sizeof models[0]; ++i)
	{
		m = dos_test_machine(t);
		if (m == NULL)
		{
			return;
		}
		dos_machine_set_cpu_model(m, models[i]);
		run_code(m, dd_view_of(push_shift, sizeof push_shift), 5);
		const bool is_8086 = models[i] == DOS_CPU_I8086;
		DD_EXPECT_EQ_U64(t, is_8086 ? 0xfffc : 0xfffe, dos_cpu_ax(&m->cpu));
		DD_EXPECT_EQ_U64(t, is_8086 ? 0 : 2, dos_cpu_bx(&m->cpu));
		DD_EXPECT(t, !dos_machine_faulted(m));
		dos_test_machine_free(t, m);
	}
}

static void test_interrupts(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}

	/* INT 10h AH=0Fh reports the mode the BIOS set at reset: mode 3, 80 columns. */
	static const uint8_t mode[] = {0xb4, 0x0f, 0xcd, 0x10};
	run_code(m, dd_view_of(mode, sizeof mode), 8);
	DD_EXPECT_EQ_U64(t, 3, dos_cpu_al(&m->cpu));
	DD_EXPECT_EQ_U64(t, 80, dos_cpu_ah(&m->cpu));

	/* A program can take a vector over and see its own handler run: mov ax,0BEEFh / iret at 4000:0000. */
	dos_mem_write16(m, 0x21 * 4, 0x0000);
	dos_mem_write16(m, 0x21 * 4 + 2, 0x4000);
	m->memory[0x40000] = 0xb8;
	m->memory[0x40001] = 0xef;
	m->memory[0x40002] = 0xbe;
	m->memory[0x40003] = 0xcf;
	static const uint8_t hook[] = {0xcd, 0x21};
	run_code(m, dd_view_of(hook, sizeof hook), 3);
	DD_EXPECT_EQ_U64(t, 0xbeef, dos_cpu_ax(&m->cpu));
	dos_test_machine_free(t, m);
}

static void test_timer(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}

	/* Channel 0 programmed for a fast tick raises IRQ 0: 1000 ticks. */
	dos_io_write8(m, 0x43, 0x36);
	dos_io_write8(m, 0x40, 0xe8);
	dos_io_write8(m, 0x40, 0x03);
	dos_pit_step(m, m->cpu_hz / 1000);
	DD_EXPECT(t, (m->pic.master.irr & 0x01) != 0);

	/* The BIOS tick count advances. */
	const uint32_t before = dos_mem_read16(m, 0x46c);
	m->cpu.flags |= DOS_FLAG_IF;
	dos_test_step(m, 64);
	DD_EXPECT(t, dos_mem_read16(m, 0x46c) != before);
	dos_test_machine_free(t, m);
}

/* Mode 0 signals its terminal count once: the counter runs on past it without raising IRQ 0 again until a new count is
   written. */
static void test_timer_one_shot(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_io_write8(m, 0x43, 0x30);
	dos_io_write8(m, 0x40, 0xe8);
	dos_io_write8(m, 0x40, 0x03);
	dos_pit_step(m, m->cpu_hz / 1000);
	DD_EXPECT(t, (m->pic.master.irr & 0x01) != 0);
	dos_pic_lower(m, 0);
	dos_pit_step(m, m->cpu_hz);
	DD_EXPECT(t, (m->pic.master.irr & 0x01) == 0);

	dos_io_write8(m, 0x40, 0xe8);
	dos_io_write8(m, 0x40, 0x03);
	dos_pit_step(m, m->cpu_hz / 1000);
	DD_EXPECT(t, (m->pic.master.irr & 0x01) != 0);
	dos_test_machine_free(t, m);
}

/* The slave's requests reach the processor through the master's IRQ 2, and a read of the master's IRR shows it. */
static void test_cascade(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	m->pic.master.irr = 0;
	m->pic.master.isr = 0;
	m->pic.slave.irr = 0;
	m->pic.slave.isr = 0;
	m->pic.master.imr = 0xfb;
	m->pic.slave.imr = 0xfe;
	uint8_t vector = 0;
	DD_EXPECT(t, !dos_pic_pending_vector(m, &vector));

	dos_pic_raise(m, 8);
	DD_EXPECT(t, dos_pic_pending_vector(m, &vector));
	DD_EXPECT_EQ_U64(t, m->pic.slave.base, vector);
	dos_io_write8(m, 0x20, 0x0a); /* read the IRR */
	DD_EXPECT_EQ_U64(t, 0x04, dos_io_read8(m, 0x20) & 0x04);
	dos_pic_acknowledge(m, vector);
	DD_EXPECT(t, !dos_pic_pending_vector(m, &vector));
	DD_EXPECT_EQ_U64(t, 0x04, m->pic.master.isr);

	/* Masked on the slave, the request does not reach the master. */
	m->pic.master.isr = 0;
	m->pic.slave.isr = 0;
	m->pic.slave.imr = 0xff;
	dos_pic_raise(m, 8);
	DD_EXPECT(t, !dos_pic_pending_vector(m, &vector));
	DD_EXPECT_EQ_U64(t, 0, dos_io_read8(m, 0x20) & 0x04);
	dos_test_machine_free(t, m);
}

static const dd_test_case cases[] = {
	{"arithmetic", test_arithmetic},
	{"i386", test_i386},
	{"models", test_models},
	{"interrupts", test_interrupts},
	{"timer", test_timer},
	{"signed-multiply", test_signed_multiply},
	{"divide-fault", test_divide_fault},
	{"carry-in", test_carry_in},
	{"invalid-encodings", test_invalid_encodings},
	{"bound", test_bound},
	{"single-step", test_single_step},
	{"interrupt-shadow", test_interrupt_shadow},
	{"timer-one-shot", test_timer_one_shot},
	{"cascade", test_cascade},
};

const dd_test_suite dos_cpu_suite = {"cpu", cases, sizeof cases / sizeof cases[0]};
