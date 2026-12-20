/* libdos by Zac Walker
 *
 * Looking at a machine: the disassembler, 8086 to the 80386's 16-bit forms, with bounded prefix runs; the state a
 * debugger captures, formatted into the caller's memory; and a program followed an instruction at a time. */

#include "libdos/debug.h"

#include "machine-state.h"

#include "suites.h"
#include "support.h"

#include <string.h>

static void place(dos_machine* m, uint32_t address, dd_view_u8 code)
{
	memcpy(m->memory + address, code.p, code.len);
}

static void test_disassembler(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	static const uint8_t code[] = {0xb8, 0x34, 0x12, 0xcd, 0x21, 0x8b, 0x46, 0xfe, 0xf3, 0xa4};
	place(m, 0x20000, dd_view_of(code, sizeof code));

	dos_disassembly line = dos_disassemble(m, 0x2000, 0);
	DD_EXPECT_STR(t, "mov ax,1234h", dd_string_cstr(line.text)); /* mov r16,imm16 */
	DD_EXPECT_EQ_U64(t, 3, line.length);                         /* is three bytes */
	line = dos_disassemble(m, 0x2000, 3);
	DD_EXPECT_STR(t, "int 21h", dd_string_cstr(line.text));
	line = dos_disassemble(m, 0x2000, 5);
	DD_EXPECT_STR(t, "mov ax,[bp-02h]", dd_string_cstr(line.text)); /* a signed displacement */
	line = dos_disassemble(m, 0x2000, 8);
	DD_EXPECT_STR(t, "rep movsb", dd_string_cstr(line.text)); /* a repeated string operation */

	static const uint8_t wide[] = {
		0x0f, 0x84, 0x03, 0x00, /* je near */
		0x0f, 0x94, 0xc3,       /* sete bl */
		0x0f, 0xb6, 0xc3,       /* movzx ax,bl */
		0x0f, 0xba, 0xe8, 0x05, /* bts ax,5 */
		0x64, 0xa0, 0x10, 0x00, /* mov al,fs:[0010h] */
	};
	place(m, 0x21000, dd_view_of(wide, sizeof wide));
	line = dos_disassemble(m, 0x2100, 0);
	DD_EXPECT_STR(t, "je 0007h", dd_string_cstr(line.text)); /* a near jcc */
	DD_EXPECT_EQ_U64(t, 4, line.length);                     /* is four bytes */
	line = dos_disassemble(m, 0x2100, 4);
	DD_EXPECT_STR(t, "sete bl", dd_string_cstr(line.text));
	line = dos_disassemble(m, 0x2100, 7);
	DD_EXPECT_STR(t, "movzx ax,bl", dd_string_cstr(line.text));
	line = dos_disassemble(m, 0x2100, 10);
	DD_EXPECT_STR(t, "bts ax,05h", dd_string_cstr(line.text));
	line = dos_disassemble(m, 0x2100, 14);
	DD_EXPECT_STR(t, "mov al,fs:[0010h]", dd_string_cstr(line.text)); /* an fs override */

	/* Long prefix runs cannot hang or overflow the stack: segment prefixes, then rep prefixes. */
	memset(m->memory + 0x22000, 0x26, 32);
	line = dos_disassemble(m, 0x2200, 0);
	DD_EXPECT(t, line.length == 1);
	DD_EXPECT_STR(t, "db 26h", dd_string_cstr(line.text));
	memset(m->memory + 0x22020, 0xf3, 32);
	line = dos_disassemble(m, 0x2200, 0x20);
	DD_EXPECT(t, line.length == 1);
	DD_EXPECT_STR(t, "db F3h", dd_string_cstr(line.text));
	dos_test_machine_free(t, m);
}

/* A capture is a fixed record of the machine, and its text goes into the caller's memory, or says how much it needs
   without writing a byte. */
static void test_state(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	static const uint8_t com[] = {0xb8, 0x34, 0x12, 0xcd, 0x20};
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\T.COM"),
	                                         dos_test_str(""), NULL));
	dos_debug_state state;
	memset(&state, 0, sizeof state);
	dos_debug_capture(m, &state);
	DD_EXPECT_EQ_U64(t, 0x100, state.ip);
	DD_EXPECT_EQ_U64(t, m->dos.psp_segment, state.cs);
	DD_EXPECT_EQ_U64(t, m->dos.psp_segment, state.psp_segment);
	DD_EXPECT_EQ_U64(t, 3, state.video_mode);
	DD_EXPECT_STR(t, "mov ax,1234h", dd_string_cstr(state.code[0].text));
	DD_EXPECT_STR(t, "int 20h", dd_string_cstr(state.code[1].text));

	/* Capturing changes nothing: the machine runs on as it would have. */
	dos_debug_capture(m, &state);
	dos_test_step(m, 1);
	DD_EXPECT_EQ_U64(t, 0x1234, dos_cpu_ax(&m->cpu));

	uint8_t small[16];
	memset(small, 0x55, sizeof small);
	size_t needed = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, dos_debug_format(&state, dd_slice_u8_make(small, sizeof small), &needed));
	DD_EXPECT(t, needed > sizeof small && needed <= DOS_DEBUG_TEXT_SIZE);
	DD_EXPECT(t, small[0] == 0x55 && small[sizeof small - 1] == 0x55);

	static uint8_t text[DOS_DEBUG_TEXT_SIZE];
	size_t length = 0;
	DD_EXPECT_OK(t, dos_debug_format(&state, dd_slice_u8_make(text, sizeof text), &length));
	DD_EXPECT_EQ_U64(t, needed, length + 1);
	DD_EXPECT_EQ_U64(t, 0, text[length]);
	const dd_string shown = dd_string_make(text, length);
	DD_EXPECT(t, dos_test_contains(shown, "AX=0000"));
	DD_EXPECT(t, dos_test_contains(shown, "IP=0100"));
	DD_EXPECT(t, dos_test_contains(shown, "mov ax,1234h"));

	/* Exactly the bytes it needs is enough. */
	size_t exact = 0;
	DD_EXPECT_OK(t, dos_debug_format(&state, dd_slice_u8_make(text, needed), &exact));
	DD_EXPECT_EQ_U64(t, length, exact);
	dos_test_machine_free(t, m);
}

/* A debugger follows a program an instruction at a time: each step moves the clock on by what it cost and counts one
   instruction, the registers show what it did, and a machine that has exited takes no step. */
static void test_step(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	static const uint8_t com[] = {0xb8, 0x34, 0x12, 0x40, 0xcd, 0x20}; /* mov ax,1234h; inc ax; int 20h */
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\T.COM"),
	                                         dos_test_str(""), NULL));
	DD_EXPECT_EQ_U64(t, 0, dos_machine_instructions(m));
	dos_debug_registers registers;
	memset(&registers, 0, sizeof registers);
	dos_debug_capture_registers(m, &registers);
	DD_EXPECT_EQ_U64(t, 0x100, registers.ip);
	DD_EXPECT_EQ_U64(t, m->dos.psp_segment, registers.cs);

	const uint64_t before = dos_machine_cycles(m);
	const uint64_t cost = dos_machine_step(m);
	DD_EXPECT(t, cost > 0);
	DD_EXPECT_EQ_U64(t, before + cost, dos_machine_cycles(m));
	DD_EXPECT_EQ_U64(t, 1, dos_machine_instructions(m));
	dos_debug_capture_registers(m, &registers);
	DD_EXPECT_EQ_U64(t, 0x1234, registers.ax);
	DD_EXPECT_EQ_U64(t, 0x103, registers.ip);
	DD_EXPECT(t, dos_machine_step(m) > 0);
	dos_debug_capture_registers(m, &registers);
	DD_EXPECT_EQ_U64(t, 0x1235, registers.ax);
	DD_EXPECT_EQ_U64(t, 2, dos_machine_instructions(m));

	dos_test_frames_until_exit(m, 10);
	DD_EXPECT(t, dos_machine_exited(m));
	const uint64_t count = dos_machine_instructions(m);
	const uint64_t cycles = dos_machine_cycles(m);
	DD_EXPECT_EQ_U64(t, 0, dos_machine_step(m));
	DD_EXPECT_EQ_U64(t, count, dos_machine_instructions(m));
	DD_EXPECT_EQ_U64(t, cycles, dos_machine_cycles(m));
	dos_test_machine_free(t, m);
}

static const dd_test_case cases[] = {
	{"disassembler", test_disassembler},
	{"state", test_state},
	{"step", test_step},
};

const dd_test_suite dos_debug_suite = {"debug", cases, sizeof cases / sizeof cases[0]};
