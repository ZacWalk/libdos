/* libdos by Zac Walker
 *
 * The processor: arithmetic and its flags, string instructions and the stack; the 80186's additions and the 80386's
 * instructions a 16-bit program built with -3 contains; the processor models; a hooked vector and the timer's IRQ 0. */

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

static const dd_test_case cases[] = {
	{"arithmetic", test_arithmetic},     {"i386", test_i386},   {"models", test_models},
	{"interrupts", test_interrupts},     {"timer", test_timer}, {"signed-multiply", test_signed_multiply},
	{"divide-fault", test_divide_fault},
};

const dd_test_suite dos_cpu_suite = {"cpu", cases, sizeof cases / sizeof cases[0]};
