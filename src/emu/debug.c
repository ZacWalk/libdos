// libdos by Zac Walker
//
// Disassembler and debug capture. Everything here reads emulated memory
// directly rather than through the bus helpers, so looking at a machine can
// never change it.

#include "libdos/debug.h"

#include "machine-state.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static const char* const reg16_names[8] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
static const char* const reg8_names[8] = {"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh"};
static const char* const segment_names[8] = {"es", "cs", "ss", "ds", "fs", "gs", "?", "?"};
static const char* const memory_forms[8] = {"bx+si", "bx+di", "bp+si", "bp+di", "si", "di", "bp", "bx"};
static const char* const alu_names[8] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
static const char* const shift_names[8] = {"rol", "ror", "rcl", "rcr", "shl", "shr", "shl", "sar"};
static const char* const condition_names[16] = {"o", "no", "b", "ae", "e", "ne", "be", "a",
                                                "s", "ns", "p", "np", "l", "ge", "le", "g"};

typedef struct decoder
{
	const dos_machine* s;
	uint16_t segment;
	uint16_t offset;
	uint16_t start;
	const char* segment_override;
} decoder;

static uint8_t decoder_byte(decoder* d)
{
	const uint32_t address = (((uint32_t)d->segment << 4) + d->offset) & 0xfffff;
	++d->offset;
	return d->s->memory[address];
}

static uint16_t decoder_word(decoder* d)
{
	const uint16_t low = decoder_byte(d);
	return (uint16_t)(low | (decoder_byte(d) << 8));
}

// An operand as the disassembler writes it: a register, or a memory form with its segment and its displacement.
typedef struct operand_text
{
	char text[40];
} operand_text;

// Decodes a modrm byte: its rm operand into *rm, and the register its reg field names into *reg when reg is not null.
static void decoder_modrm(decoder* d, bool word_size, operand_text* rm, const char** reg)
{
	const uint8_t m = decoder_byte(d);
	const uint32_t mode = (m >> 6) & 3u;
	const uint32_t which = (m >> 3) & 7u;
	const uint32_t base = m & 7u;

	if (reg != NULL)
	{
		*reg = word_size ? reg16_names[which] : reg8_names[which];
	}

	if (mode == 3)
	{
		snprintf(rm->text, sizeof rm->text, "%s", word_size ? reg16_names[base] : reg8_names[base]);
		return;
	}

	const char* segment = d->segment_override != NULL ? d->segment_override : "";
	char displacement[16] = {0};
	if (mode == 0 && base == 6)
	{
		snprintf(rm->text, sizeof rm->text, "%s[%04" PRIX16 "h]", segment, decoder_word(d));
		return;
	}
	if (mode == 1)
	{
		const int8_t disp = (int8_t)decoder_byte(d);
		const uint8_t magnitude = (uint8_t)(disp < 0 ? -disp : disp);
		snprintf(displacement, sizeof(displacement), "%c%02" PRIX8 "h", disp < 0 ? '-' : '+', magnitude);
	}
	else if (mode == 2)
	{
		snprintf(displacement, sizeof(displacement), "+%04" PRIX16 "h", decoder_word(d));
	}
	snprintf(rm->text, sizeof rm->text, "%s[%s%s]", segment, memory_forms[base], displacement);
}

// The reg field of the modrm byte at at, without moving past it: the operation a group opcode names.
static uint32_t decoder_modrm_op(const decoder* d, uint16_t at)
{
	const uint32_t address = (((uint32_t)d->segment << 4) + at) & 0xfffff;
	return (d->s->memory[address] >> 3) & 7u;
}

dos_disassembly dos_disassemble(const dos_machine* s, uint16_t segment, uint16_t offset)
{
	dos_disassembly result;
	memset(&result, 0, sizeof result);
	result.length = 1;
	decoder d = {.s = s, .segment = segment, .offset = offset, .start = offset};

	operand_text rm = {{0}};
	const char* reg = "";
	char text[64] = {0};
	char lead[32] = {0};
	dos_string_buf lead_text = dos_string_buf_make(dd_slice_of(lead, sizeof lead));
	uint32_t prefixes = 0;

	for (;;)
	{
		const uint8_t opcode = decoder_byte(&d);
		const bool word_size = (opcode & 1) != 0;
		const bool direction = (opcode & 2) != 0;

		if (opcode == 0x26 || opcode == 0x2e || opcode == 0x36 || opcode == 0x3e || opcode == 0x64 || opcode == 0x65 ||
		    opcode == 0xf0 || opcode == 0xf2 || opcode == 0xf3)
		{
			// Bound prefix chains so a run of repeated prefix bytes in data
			// cannot loop forever or overflow the stack.
			if (++prefixes > 14)
			{
				d.offset = (uint16_t)(offset + 1);
				lead_text = dos_string_buf_make(dd_slice_of(lead, sizeof lead));
				snprintf(text, sizeof(text), "db %02" PRIX8 "h",
				         s->memory[(((uint32_t)segment << 4) + offset) & 0xfffff]);
				break;
			}
			if (opcode == 0x26 || opcode == 0x2e || opcode == 0x36 || opcode == 0x3e)
			{
				static const char* const names[4] = {"es:", "cs:", "ss:", "ds:"};
				d.segment_override = names[(opcode >> 3) & 3];
			}
			else if (opcode == 0x64 || opcode == 0x65)
			{
				d.segment_override = opcode == 0x64 ? "fs:" : "gs:";
			}
			else
			{
				dos_string_buf_add(&lead_text,
				                   dd_string_cstr(opcode == 0xf0 ? "lock " : (opcode == 0xf2 ? "repne " : "rep ")));
			}
			continue;
		}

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
		case 0x38: case 0x39: case 0x3a: case 0x3b:
			// clang-format on
			decoder_modrm(&d, word_size, &rm, &reg);
			if (direction)
			{
				snprintf(text, sizeof(text), "%s %s,%s", alu_names[(opcode >> 3) & 7], reg, rm.text);
			}
			else
			{
				snprintf(text, sizeof(text), "%s %s,%s", alu_names[(opcode >> 3) & 7], rm.text, reg);
			}
			break;

			// clang-format off
		case 0x04: case 0x05: case 0x0c: case 0x0d:
		case 0x14: case 0x15: case 0x1c: case 0x1d:
		case 0x24: case 0x25: case 0x2c: case 0x2d:
		case 0x34: case 0x35: case 0x3c: case 0x3d:
			// clang-format on
			snprintf(text, sizeof(text), "%s %s,%04" PRIX16 "h", alu_names[(opcode >> 3) & 7], word_size ? "ax" : "al",
			         (uint16_t)(word_size ? decoder_word(&d) : decoder_byte(&d)));
			break;

		case 0x06:
		case 0x0e:
		case 0x16:
		case 0x1e: snprintf(text, sizeof(text), "push %s", segment_names[(opcode >> 3) & 3]); break;
		case 0x07:
		case 0x17:
		case 0x1f: snprintf(text, sizeof(text), "pop %s", segment_names[(opcode >> 3) & 3]); break;

		case 0x27: snprintf(text, sizeof(text), "daa"); break;
		case 0x2f: snprintf(text, sizeof(text), "das"); break;
		case 0x37: snprintf(text, sizeof(text), "aaa"); break;
		case 0x3f:
			snprintf(text, sizeof(text), "aas");
			break;

			// clang-format off
		case 0x40: case 0x41: case 0x42: case 0x43:
		case 0x44: case 0x45: case 0x46: case 0x47:
			snprintf(text, sizeof(text), "inc %s", reg16_names[opcode & 7]);
			break;
		case 0x48: case 0x49: case 0x4a: case 0x4b:
		case 0x4c: case 0x4d: case 0x4e: case 0x4f:
			snprintf(text, sizeof(text), "dec %s", reg16_names[opcode & 7]);
			break;
		case 0x50: case 0x51: case 0x52: case 0x53:
		case 0x54: case 0x55: case 0x56: case 0x57:
			snprintf(text, sizeof(text), "push %s", reg16_names[opcode & 7]);
			break;
		case 0x58: case 0x59: case 0x5a: case 0x5b:
		case 0x5c: case 0x5d: case 0x5e: case 0x5f:
			snprintf(text, sizeof(text), "pop %s", reg16_names[opcode & 7]);
			break;
			// clang-format on

		case 0x60: snprintf(text, sizeof(text), "pusha"); break;
		case 0x61: snprintf(text, sizeof(text), "popa"); break;
		case 0x68: snprintf(text, sizeof(text), "push %04" PRIX16 "h", decoder_word(&d)); break;
		case 0x6a:
			snprintf(text, sizeof(text), "push %02" PRIX8 "h", decoder_byte(&d));
			break;

			// clang-format off
		case 0x70: case 0x71: case 0x72: case 0x73:
		case 0x74: case 0x75: case 0x76: case 0x77:
		case 0x78: case 0x79: case 0x7a: case 0x7b:
		case 0x7c: case 0x7d: case 0x7e: case 0x7f:
			// clang-format on
			{
				const int8_t rel = (int8_t)decoder_byte(&d);
				snprintf(text, sizeof(text), "j%s %04" PRIX16 "h", condition_names[opcode & 0x0f],
				         (uint16_t)(d.offset + rel));
				break;
			}

		case 0x80:
		case 0x81:
		case 0x82:
		case 0x83:
		{
			const uint32_t operation = decoder_modrm_op(&d, d.offset);
			decoder_modrm(&d, word_size, &rm, NULL);
			const uint16_t immediate = (uint16_t)(opcode == 0x81 ? decoder_word(&d) : decoder_byte(&d));
			snprintf(text, sizeof(text), "%s %s,%04" PRIX16 "h", alu_names[operation], rm.text, immediate);
			break;
		}

		case 0x84:
		case 0x85:
			decoder_modrm(&d, word_size, &rm, &reg);
			snprintf(text, sizeof(text), "test %s,%s", rm.text, reg);
			break;
		case 0x86:
		case 0x87:
			decoder_modrm(&d, word_size, &rm, &reg);
			snprintf(text, sizeof(text), "xchg %s,%s", rm.text, reg);
			break;
		case 0x88:
		case 0x89:
		case 0x8a:
		case 0x8b:
			decoder_modrm(&d, word_size, &rm, &reg);
			if (direction)
			{
				snprintf(text, sizeof(text), "mov %s,%s", reg, rm.text);
			}
			else
			{
				snprintf(text, sizeof(text), "mov %s,%s", rm.text, reg);
			}
			break;
		case 0x8c:
		case 0x8e:
		{
			const uint32_t which = decoder_modrm_op(&d, d.offset);
			decoder_modrm(&d, true, &rm, NULL);
			if (opcode == 0x8c)
			{
				snprintf(text, sizeof(text), "mov %s,%s", rm.text, segment_names[which]);
			}
			else
			{
				snprintf(text, sizeof(text), "mov %s,%s", segment_names[which], rm.text);
			}
			break;
		}
		case 0x8d:
			decoder_modrm(&d, true, &rm, &reg);
			snprintf(text, sizeof(text), "lea %s,%s", reg, rm.text);
			break;
		case 0x8f:
			decoder_modrm(&d, true, &rm, NULL);
			snprintf(text, sizeof(text), "pop %s", rm.text);
			break;

		case 0x90:
			snprintf(text, sizeof(text), "nop");
			break;
			// clang-format off
		case 0x91: case 0x92: case 0x93: case 0x94:
		case 0x95: case 0x96: case 0x97:
			snprintf(text, sizeof(text), "xchg ax,%s", reg16_names[opcode & 7]);
			break;
		// clang-format on
		case 0x98: snprintf(text, sizeof(text), "cbw"); break;
		case 0x99: snprintf(text, sizeof(text), "cwd"); break;
		case 0x9a:
		{
			const uint16_t target = decoder_word(&d);
			snprintf(text, sizeof(text), "call %04" PRIX16 ":%04" PRIX16, decoder_word(&d), target);
			break;
		}
		case 0x9c: snprintf(text, sizeof(text), "pushf"); break;
		case 0x9d: snprintf(text, sizeof(text), "popf"); break;
		case 0x9e: snprintf(text, sizeof(text), "sahf"); break;
		case 0x9f: snprintf(text, sizeof(text), "lahf"); break;

		case 0xa0:
		case 0xa1:
			snprintf(text, sizeof(text), "mov %s,%s[%04" PRIX16 "h]", word_size ? "ax" : "al",
			         d.segment_override ? d.segment_override : "", decoder_word(&d));
			break;
		case 0xa2:
		case 0xa3:
			snprintf(text, sizeof(text), "mov %s[%04" PRIX16 "h],%s", d.segment_override ? d.segment_override : "",
			         decoder_word(&d), word_size ? "ax" : "al");
			break;
			// clang-format off
		case 0xa4: case 0xa5: snprintf(text, sizeof(text), "movs%c", word_size ? 'w' : 'b'); break;
		case 0xa6: case 0xa7: snprintf(text, sizeof(text), "cmps%c", word_size ? 'w' : 'b'); break;
		case 0xa8: case 0xa9:
			snprintf(text, sizeof(text), "test %s,%04" PRIX16 "h", word_size ? "ax" : "al",
			         (uint16_t)(word_size ? decoder_word(&d) : decoder_byte(&d)));
			break;
		case 0xaa: case 0xab: snprintf(text, sizeof(text), "stos%c", word_size ? 'w' : 'b'); break;
		case 0xac: case 0xad: snprintf(text, sizeof(text), "lods%c", word_size ? 'w' : 'b'); break;
		case 0xae: case 0xaf: snprintf(text, sizeof(text), "scas%c", word_size ? 'w' : 'b'); break;
			// clang-format on

			// clang-format off
		case 0xb0: case 0xb1: case 0xb2: case 0xb3:
		case 0xb4: case 0xb5: case 0xb6: case 0xb7:
			snprintf(text, sizeof(text), "mov %s,%02" PRIX8 "h", reg8_names[opcode & 7], decoder_byte(&d));
			break;
		case 0xb8: case 0xb9: case 0xba: case 0xbb:
		case 0xbc: case 0xbd: case 0xbe: case 0xbf:
			snprintf(text, sizeof(text), "mov %s,%04" PRIX16 "h", reg16_names[opcode & 7], decoder_word(&d));
			break;
			// clang-format on

		case 0xc0:
		case 0xc1:
		{
			const uint32_t operation = decoder_modrm_op(&d, d.offset);
			decoder_modrm(&d, word_size, &rm, NULL);
			snprintf(text, sizeof(text), "%s %s,%02" PRIX8 "h", shift_names[operation], rm.text, decoder_byte(&d));
			break;
		}
		case 0xc2: snprintf(text, sizeof(text), "ret %04" PRIX16 "h", decoder_word(&d)); break;
		case 0xc3: snprintf(text, sizeof(text), "ret"); break;
		case 0xc4:
		case 0xc5:
			decoder_modrm(&d, true, &rm, &reg);
			snprintf(text, sizeof(text), "%s %s,%s", opcode == 0xc4 ? "les" : "lds", reg, rm.text);
			break;
		case 0xc6:
		case 0xc7:
			decoder_modrm(&d, word_size, &rm, NULL);
			snprintf(text, sizeof(text), "mov %s,%04" PRIX16 "h", rm.text,
			         (uint16_t)(word_size ? decoder_word(&d) : decoder_byte(&d)));
			break;
		case 0xc8:
		{
			// The word is read first: its argument order is unspecified, and the encoding puts it first.
			const uint16_t frame = decoder_word(&d);
			snprintf(text, sizeof(text), "enter %04" PRIX16 "h,%02" PRIX8 "h", frame, decoder_byte(&d));
			break;
		}
		case 0xc9: snprintf(text, sizeof(text), "leave"); break;
		case 0xca: snprintf(text, sizeof(text), "retf %04" PRIX16 "h", decoder_word(&d)); break;
		case 0xcb: snprintf(text, sizeof(text), "retf"); break;
		case 0xcc: snprintf(text, sizeof(text), "int 3"); break;
		case 0xcd: snprintf(text, sizeof(text), "int %02" PRIX8 "h", decoder_byte(&d)); break;
		case 0xce: snprintf(text, sizeof(text), "into"); break;
		case 0xcf: snprintf(text, sizeof(text), "iret"); break;

		case 0xd0:
		case 0xd1:
		case 0xd2:
		case 0xd3:
		{
			const uint32_t operation = decoder_modrm_op(&d, d.offset);
			decoder_modrm(&d, word_size, &rm, NULL);
			snprintf(text, sizeof(text), "%s %s,%s", shift_names[operation], rm.text, (opcode & 2) == 0 ? "1" : "cl");
			break;
		}
		case 0xd4: snprintf(text, sizeof(text), "aam %02" PRIX8 "h", decoder_byte(&d)); break;
		case 0xd5: snprintf(text, sizeof(text), "aad %02" PRIX8 "h", decoder_byte(&d)); break;
		case 0xd7: snprintf(text, sizeof(text), "xlat"); break;

		case 0xe0:
		case 0xe1:
		case 0xe2:
		case 0xe3:
		{
			static const char* const names[4] = {"loopne", "loope", "loop", "jcxz"};
			const int8_t rel = (int8_t)decoder_byte(&d);
			snprintf(text, sizeof(text), "%s %04" PRIX16 "h", names[opcode & 3], (uint16_t)(d.offset + rel));
			break;
		}
		case 0xe4:
		case 0xe5:
			snprintf(text, sizeof(text), "in %s,%02" PRIX8 "h", word_size ? "ax" : "al", decoder_byte(&d));
			break;
		case 0xe6:
		case 0xe7:
			snprintf(text, sizeof(text), "out %02" PRIX8 "h,%s", decoder_byte(&d), word_size ? "ax" : "al");
			break;
		case 0xe8:
		{
			const int16_t rel = (int16_t)decoder_word(&d);
			snprintf(text, sizeof(text), "call %04" PRIX16 "h", (uint16_t)(d.offset + rel));
			break;
		}
		case 0xe9:
		{
			const int16_t rel = (int16_t)decoder_word(&d);
			snprintf(text, sizeof(text), "jmp %04" PRIX16 "h", (uint16_t)(d.offset + rel));
			break;
		}
		case 0xea:
		{
			const uint16_t target = decoder_word(&d);
			snprintf(text, sizeof(text), "jmp %04" PRIX16 ":%04" PRIX16, decoder_word(&d), target);
			break;
		}
		case 0xeb:
		{
			const int8_t rel = (int8_t)decoder_byte(&d);
			snprintf(text, sizeof(text), "jmp %04" PRIX16 "h", (uint16_t)(d.offset + rel));
			break;
		}
			// clang-format off
		case 0xec: case 0xed: snprintf(text, sizeof(text), "in %s,dx", word_size ? "ax" : "al"); break;
		case 0xee: case 0xef: snprintf(text, sizeof(text), "out dx,%s", word_size ? "ax" : "al"); break;
		// clang-format on
		case 0xf4: snprintf(text, sizeof(text), "hlt"); break;
		case 0xf5: snprintf(text, sizeof(text), "cmc"); break;

		case 0xf6:
		case 0xf7:
		{
			static const char* const names[8] = {"test", "test", "not", "neg", "mul", "imul", "div", "idiv"};
			const uint32_t operation = decoder_modrm_op(&d, d.offset);
			decoder_modrm(&d, word_size, &rm, NULL);
			if (operation < 2)
			{
				snprintf(text, sizeof(text), "test %s,%04" PRIX16 "h", rm.text,
				         (uint16_t)(word_size ? decoder_word(&d) : decoder_byte(&d)));
			}
			else
			{
				snprintf(text, sizeof(text), "%s %s", names[operation], rm.text);
			}
			break;
		}

		case 0xf8: snprintf(text, sizeof(text), "clc"); break;
		case 0xf9: snprintf(text, sizeof(text), "stc"); break;
		case 0xfa: snprintf(text, sizeof(text), "cli"); break;
		case 0xfb: snprintf(text, sizeof(text), "sti"); break;
		case 0xfc: snprintf(text, sizeof(text), "cld"); break;
		case 0xfd: snprintf(text, sizeof(text), "std"); break;

		case 0xfe:
		case 0xff:
		{
			static const char* const names[8] = {"inc", "dec", "call", "call far", "jmp", "jmp far", "push", "?"};
			const uint32_t operation = decoder_modrm_op(&d, d.offset);
			decoder_modrm(&d, word_size, &rm, NULL);
			snprintf(text, sizeof(text), "%s %s", names[operation], rm.text);
			break;
		}

		case 0x0f: // 80286/80386 two-byte opcodes
		{
			const uint8_t second = decoder_byte(&d);
			if (second >= 0x80 && second <= 0x8f)
			{
				const int16_t rel = (int16_t)decoder_word(&d);
				snprintf(text, sizeof(text), "j%s %04" PRIX16 "h", condition_names[second & 0x0f],
				         (uint16_t)(d.offset + rel));
			}
			else if (second >= 0x90 && second <= 0x9f)
			{
				decoder_modrm(&d, false, &rm, NULL);
				snprintf(text, sizeof(text), "set%s %s", condition_names[second & 0x0f], rm.text);
			}
			else if (second == 0xa0 || second == 0xa8)
			{
				snprintf(text, sizeof(text), "push %s", second == 0xa0 ? "fs" : "gs");
			}
			else if (second == 0xa1 || second == 0xa9)
			{
				snprintf(text, sizeof(text), "pop %s", second == 0xa1 ? "fs" : "gs");
			}
			else if (second == 0xa3 || second == 0xab || second == 0xb3 || second == 0xbb)
			{
				static const char* const names[4] = {"bt", "bts", "btr", "btc"};
				decoder_modrm(&d, true, &rm, &reg);
				snprintf(text, sizeof(text), "%s %s,%s", names[(second >> 3) & 3], rm.text, reg);
			}
			else if (second == 0xba)
			{
				static const char* const names[8] = {"?", "?", "?", "?", "bt", "bts", "btr", "btc"};
				const uint32_t operation = decoder_modrm_op(&d, d.offset);
				decoder_modrm(&d, true, &rm, NULL);
				snprintf(text, sizeof(text), "%s %s,%02" PRIX8 "h", names[operation], rm.text, decoder_byte(&d));
			}
			else if (second == 0xa4 || second == 0xa5 || second == 0xac || second == 0xad)
			{
				const char* const name = second < 0xac ? "shld" : "shrd";
				decoder_modrm(&d, true, &rm, &reg);
				if ((second & 1) == 0)
				{
					snprintf(text, sizeof(text), "%s %s,%s,%02" PRIX8 "h", name, rm.text, reg, decoder_byte(&d));
				}
				else
				{
					snprintf(text, sizeof(text), "%s %s,%s,cl", name, rm.text, reg);
				}
			}
			else if (second == 0xaf)
			{
				decoder_modrm(&d, true, &rm, &reg);
				snprintf(text, sizeof(text), "imul %s,%s", reg, rm.text);
			}
			else if (second == 0xb2 || second == 0xb4 || second == 0xb5)
			{
				const char* const name = second == 0xb2 ? "lss" : (second == 0xb4 ? "lfs" : "lgs");
				decoder_modrm(&d, true, &rm, &reg);
				snprintf(text, sizeof(text), "%s %s,%s", name, reg, rm.text);
			}
			else if (second == 0xb6 || second == 0xb7 || second == 0xbe || second == 0xbf)
			{
				// The destination is always the wider register, so the rm and
				// the reg halves of the modrm are not the same width.
				const uint32_t which = decoder_modrm_op(&d, d.offset);
				decoder_modrm(&d, (second & 1) != 0, &rm, NULL);
				snprintf(text, sizeof(text), "%s %s,%s", second < 0xbe ? "movzx" : "movsx", reg16_names[which],
				         rm.text);
			}
			else if (second == 0xbc || second == 0xbd)
			{
				decoder_modrm(&d, true, &rm, &reg);
				snprintf(text, sizeof(text), "%s %s,%s", second == 0xbc ? "bsf" : "bsr", reg, rm.text);
			}
			else if (second == 0x01)
			{
				const uint32_t operation = decoder_modrm_op(&d, d.offset);
				decoder_modrm(&d, true, &rm, NULL);
				snprintf(text, sizeof(text), "%s %s", operation == 4 ? "smsw" : "?", rm.text);
			}
			else
			{
				snprintf(text, sizeof(text), "db 0Fh,%02" PRIX8 "h", second);
			}
			break;
		}

		default: snprintf(text, sizeof(text), "db %02" PRIX8 "h", opcode); break;
		}
		break;
	}
	result.length = (uint16_t)(d.offset - offset);
	if (result.length == 0)
	{
		result.length = 1;
	}
	// The prefixes, then the instruction, cut to what the text holds. The lead is NUL-terminated by its buffer.
	dos_string_buf line = dos_string_buf_make(dd_slice_of(result.text, sizeof result.text));
	dos_string_buf_add(&line, dd_string_cstr(lead));
	dos_string_buf_add(&line, dd_string_cstr(text));
	for (uint32_t i = 0; i < result.length && i < 15; ++i)
	{
		snprintf(result.bytes + (size_t)i * 2, sizeof(result.bytes) - (size_t)i * 2, "%02" PRIX8,
		         s->memory[(((uint32_t)segment << 4) + offset + i) & 0xfffff]);
	}
	return result;
}

void dos_debug_capture_registers(const dos_machine* s, dos_debug_registers* out)
{
	const dos_cpu_state* c = &s->cpu;
	out->ax = dos_cpu_ax(c);
	out->bx = dos_cpu_bx(c);
	out->cx = dos_cpu_cx(c);
	out->dx = dos_cpu_dx(c);
	out->si = dos_cpu_si(c);
	out->di = dos_cpu_di(c);
	out->bp = dos_cpu_bp(c);
	out->sp = dos_cpu_sp(c);
	out->cs = dos_cpu_cs(c);
	out->ds = dos_cpu_ds(c);
	out->es = dos_cpu_es(c);
	out->ss = dos_cpu_ss(c);
	out->ip = c->ip;
	out->flags = c->flags;
}

void dos_debug_capture(const dos_machine* s, dos_debug_state* out)
{
	const dos_cpu_state* c = &s->cpu;
	out->ax = dos_cpu_ax(c);
	out->bx = dos_cpu_bx(c);
	out->cx = dos_cpu_cx(c);
	out->dx = dos_cpu_dx(c);
	out->si = dos_cpu_si(c);
	out->di = dos_cpu_di(c);
	out->bp = dos_cpu_bp(c);
	out->sp = dos_cpu_sp(c);
	out->cs = dos_cpu_cs(c);
	out->ds = dos_cpu_ds(c);
	out->es = dos_cpu_es(c);
	out->ss = dos_cpu_ss(c);
	out->ip = c->ip;
	out->flags = c->flags;
	out->cycles = s->cycles;

	out->video_mode = s->vga.mode;
	// The picture is at most DOS_VGA_MAX_WIDTH x MAX_HEIGHT.
	out->video_width = (int32_t)s->vga.width;
	out->video_height = (int32_t)s->vga.height;

	out->psp_segment = s->dos.psp_segment;
	out->dta = s->dos.dta;
	out->open_files = 0;
	for (size_t i = 0; i < DOS_MAX_FILES; ++i)
	{
		const dos_file* file = &s->dos.files[i];
		if (file->references > 0 && file->device == DOS_DEVICE_NONE)
		{
			++out->open_files;
		}
	}

	out->free_paragraphs = 0;
	out->largest_block = 0;
	uint16_t mcb = s->dos.first_mcb;
	for (uint32_t guard = 0; guard < 256 && mcb != 0; ++guard)
	{
		const uint32_t base = (uint32_t)mcb << 4;
		if (base + 16 >= DOS_MEMORY_SIZE)
		{
			break;
		}
		const uint8_t type = s->memory[base];
		const uint16_t owner = (uint16_t)(s->memory[base + 1] | (s->memory[base + 2] << 8));
		const uint16_t size = (uint16_t)(s->memory[base + 3] | (s->memory[base + 4] << 8));
		if (owner == 0)
		{
			out->free_paragraphs = (uint16_t)(out->free_paragraphs + size);
			if (size > out->largest_block)
			{
				out->largest_block = size;
			}
		}
		if (type != 'M')
		{
			break;
		}
		mcb = (uint16_t)(mcb + size + 1);
	}

	out->timer_ticks = s->bios.ticks;
	out->timer_reload = s->pit.channel[0].reload;
	out->adlib_active = s->sound.opl.enabled;

	uint16_t offset = c->ip;
	for (size_t i = 0; i < sizeof out->code / sizeof out->code[0]; ++i)
	{
		out->code[i] = dos_disassemble(s, dos_cpu_cs(c), offset);
		offset = (uint16_t)(offset + out->code[i].length);
	}
}

// Where the state is written as text: the most dos_debug_format writes.
typedef struct debug_text_storage
{
	char text[DOS_DEBUG_TEXT_SIZE];
} debug_text_storage;

// The state as text into storage: the text's length.
static size_t debug_text(const dos_debug_state* state, debug_text_storage* storage)
{
	char* text = storage->text;
	const size_t cap = sizeof storage->text;
	const int header = snprintf(text, cap,
	                            "AX=%04" PRIX16 " BX=%04" PRIX16 " CX=%04" PRIX16 " DX=%04" PRIX16 " SI=%04" PRIX16
	                            " DI=%04" PRIX16 " BP=%04" PRIX16 " SP=%04" PRIX16 "\n"
	                            "DS=%04" PRIX16 " ES=%04" PRIX16 " SS=%04" PRIX16 " CS=%04" PRIX16 " IP=%04" PRIX16
	                            " FL=%04" PRIX16 " [%c%c%c%c%c%c%c%c]\n"
	                            "cycles=%" PRIu64 " mode=%02" PRIX8 " %" PRId32 "x%" PRId32 " psp=%04" PRIX16
	                            " dta=%04" PRIX16 ":%04" PRIX16 " free=%" PRIu32 "K largest=%" PRIu32 "K\n"
	                            "files=%" PRIu32 " ticks=%" PRIu32 " timer=%" PRIu16 " adlib=%s\n",
	                            state->ax, state->bx, state->cx, state->dx, state->si, state->di, state->bp, state->sp,
	                            state->ds, state->es, state->ss, state->cs, state->ip, state->flags,
	                            (state->flags & DOS_FLAG_OF) ? 'O' : '-', (state->flags & DOS_FLAG_DF) ? 'D' : '-',
	                            (state->flags & DOS_FLAG_IF) ? 'I' : '-', (state->flags & DOS_FLAG_SF) ? 'S' : '-',
	                            (state->flags & DOS_FLAG_ZF) ? 'Z' : '-', (state->flags & DOS_FLAG_AF) ? 'A' : '-',
	                            (state->flags & DOS_FLAG_PF) ? 'P' : '-', (state->flags & DOS_FLAG_CF) ? 'C' : '-',
	                            state->cycles, state->video_mode, state->video_width, state->video_height,
	                            state->psp_segment, (uint16_t)(state->dta >> 16), (uint16_t)state->dta,
	                            (uint32_t)state->free_paragraphs / 64, (uint32_t)state->largest_block / 64,
	                            state->open_files, state->timer_ticks, state->timer_reload,
	                            state->adlib_active ? "yes" : "no");
	size_t written = header > 0 ? (size_t)header : 0;
	uint16_t offset = state->ip;
	for (size_t i = 0; i < DOS_DEBUG_CODE_LINES && written < cap - 1; ++i)
	{
		const dos_disassembly* line = &state->code[i];
		const int n = snprintf(text + written, cap - written, "%04" PRIX16 ":%04" PRIX16 "  %-12s %s\n", state->cs,
		                       offset, line->bytes, line->text);
		written += n > 0 ? (size_t)n : 0;
		offset = (uint16_t)(offset + line->length);
	}
	return written < cap - 1 ? written : cap - 1;
}

dd_status dos_debug_format(const dos_debug_state* state, dd_slice_u8 out, size_t* length)
{
	debug_text_storage storage;
	const size_t n = debug_text(state, &storage);
	if (out.len < n + 1)
	{
		*length = n + 1;
		return DD_TOO_SMALL;
	}
	memcpy(out.p, storage.text, n);
	out.p[n] = 0;
	*length = n;
	return DD_OK;
}
