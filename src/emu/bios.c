// libdos by Zac Walker
//
// PC BIOS services. Everything a DOS program can reach through INT 10h-1Ah,
// plus the INT 33h mouse driver. State that programs are known to read behind
// the BIOS's back - the keyboard buffer, the tick count, the video fields -
// lives in the BIOS data area in emulated memory rather than in struct fields.

#include "bios.h"

#include "host-calls.h"
#include "machine-state.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// Scancode set 1 to ASCII. Index is the make code; 0 means the key has no
// character and INT 16h reports it as an extended key.
// clang-format off
static const uint8_t ascii_plain[0x59] = {
	0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', 8, 9,
	'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', 13, 0, 'a', 's',
	'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\', 'z', 'x', 'c', 'v',
	'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
	'2', '3', '0', '.', 0, 0, 0, 0, 0,
};

static const uint8_t ascii_shifted[0x59] = {
	0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', 8, 0,
	'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', 13, 0, 'A', 'S',
	'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|', 'Z', 'X', 'C', 'V',
	'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ', 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 0, 0, 0, '7', '8', '9', '-', '4', '5', '6', '+', '1',
	'2', '3', '0', '.', 0, 0, 0, 0, 0,
};
// clang-format on

static uint16_t buffer_head(dos_machine* s)
{
	return dos_read16(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_HEAD);
}

static uint16_t buffer_tail(dos_machine* s)
{
	return dos_read16(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_TAIL);
}

static uint16_t next_slot(uint16_t offset)
{
	offset = (uint16_t)(offset + 2);
	if (offset >= DOS_BDA_KEYBOARD_BUFFER_END)
	{
		offset = DOS_BDA_KEYBOARD_BUFFER;
	}
	return offset;
}

static void set_carry(dos_machine* s, bool on)
{
	dos_cpu_set_iret_flag(s, DOS_FLAG_CF, on);
}

static void set_zero(dos_machine* s, bool on)
{
	dos_cpu_set_iret_flag(s, DOS_FLAG_ZF, on);
}

// The mouse driver's power-on state: the mouse_state defaults, everything else zero.
static dos_mouse_state mouse_defaults(void)
{
	return (dos_mouse_state){.present = true,
	                         .visible = -1,
	                         .max_x = 639,
	                         .max_y = 199,
	                         .granularity_x = 8,
	                         .granularity_y = 8};
}

// Where boot mode's ROM keeps its tables: the IBM PC's own addresses.
static const uint16_t rom_diskette_table = 0xefc7;
static const uint16_t rom_video_table = 0xf0a4;

void dos_bios_reset(dos_machine* s)
{
	dos_bios_state fresh;
	memset(&fresh, 0, sizeof fresh);
	fresh.equipment = 0x0021;
	fresh.mouse = mouse_defaults();
	for (size_t i = 0; i < DOS_BIOS_DRIVE_COUNT; ++i)
	{
		fresh.drives[i] = s->bios.drives[i];
	}
	fresh.boot_drive = s->bios.boot_drive;
	fresh.memory_kb = (uint16_t)(s->ram_end / 1024);
	s->bios = fresh;

	memset(s->memory + 0x400, 0, 0x100);
	dos_write16(s, DOS_BDA_SEGMENT, 0x00, 0x03f8); // COM1
	dos_write16(s, DOS_BDA_SEGMENT, 0x08, 0x0378); // LPT1
	dos_write16(s, DOS_BDA_SEGMENT, 0x10, s->bios.equipment);
	dos_write16(s, DOS_BDA_SEGMENT, 0x13, s->bios.memory_kb);
	dos_write16(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_HEAD, DOS_BDA_KEYBOARD_BUFFER);
	dos_write16(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_TAIL, DOS_BDA_KEYBOARD_BUFFER);
	dos_write16(s, DOS_BDA_SEGMENT, 0x80, DOS_BDA_KEYBOARD_BUFFER);
	dos_write16(s, DOS_BDA_SEGMENT, 0x82, DOS_BDA_KEYBOARD_BUFFER_END);
	dos_write8(s, DOS_BDA_SEGMENT, 0x96, 0x10); // enhanced keyboard present
}

bool dos_bios_drive_index(uint8_t drive, size_t* index)
{
	switch (drive)
	{
	case 0x00: *index = 0; return true;
	case 0x01: *index = 1; return true;
	case 0x80: *index = 2; return true;
	case 0x81: *index = 3; return true;
	default: return false;
	}
}

void dos_bios_reset_pc(dos_machine* s)
{
	uint8_t* rom = s->memory + 0xf0000;

	// The power-on entry: a callback that starts the machine again, which is
	// where FDISK's reboot - a far jump to FFFF:0000 - lands.
	rom[0xfff0] = DOS_CALLBACK_OPCODE;
	rom[0xfff1] = DOS_CALLBACK_POWER_ON;
	rom[0xfff2] = 0xf4; // HLT
	// NOLINTNEXTLINE(bugprone-not-null-terminated-result): the ROM's date is 8 bytes with no terminator
	memcpy(rom + 0xfff5, "10/27/82", 8);
	rom[0xfffe] = 0xff; // model: IBM PC

	// The 5150's diskette parameters and 6845 tables, which DOS copies and patches.
	static const uint8_t diskette[11] = {0xdf, 0x02, 0x25, 0x02, 0x09, 0x2a, 0xff, 0x50, 0xf6, 0x0f, 0x02};
	memcpy(rom + rom_diskette_table, diskette, sizeof diskette);
	// clang-format off
	static const uint8_t video[88] = {
		0x38, 0x28, 0x2d, 0x0a, 0x1f, 0x06, 0x19, 0x1c, 0x02, 0x07, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
		0x71, 0x50, 0x5a, 0x0a, 0x1f, 0x06, 0x19, 0x1c, 0x02, 0x07, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
		0x38, 0x28, 0x2d, 0x0a, 0x7f, 0x06, 0x64, 0x70, 0x02, 0x01, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00,
		0x61, 0x50, 0x52, 0x0f, 0x19, 0x06, 0x19, 0x19, 0x02, 0x0d, 0x0b, 0x0c, 0x00, 0x00, 0x00, 0x00,
		0x00, 0x08, 0x00, 0x10, 0x00, 0x40, 0x00, 0x40, 0x28, 0x28, 0x50, 0x50, 0x28, 0x28, 0x50, 0x50,
		0x2c, 0x28, 0x2d, 0x29, 0x2a, 0x2e, 0x1e, 0x29,
	};
	// clang-format on
	memcpy(rom + rom_video_table, video, sizeof video);
	dos_write16(s, 0, 0x1d * 4, rom_video_table);
	dos_write16(s, 0, 0x1d * 4 + 2, 0xf000);
	dos_write16(s, 0, 0x1e * 4, rom_diskette_table);
	dos_write16(s, 0, 0x1e * 4 + 2, 0xf000);
	dos_write16(s, 0, 0x1f * 4, 0);
	dos_write16(s, 0, 0x1f * 4 + 2, 0);

	// One floppy drive at least, as every 5150 had, and a second if attached;
	// an 83-key keyboard; the hard disks the host attached.
	const bool two_floppies = dos_drive_present(&s->bios.drives[1].drive);
	s->bios.equipment = (uint16_t)(two_floppies ? 0x0061 : 0x0021);
	dos_write16(s, DOS_BDA_SEGMENT, 0x10, s->bios.equipment);
	dos_write8(s, DOS_BDA_SEGMENT, 0x75,
	           (uint8_t)((dos_drive_present(&s->bios.drives[2].drive) ? 1 : 0) +
	                     (dos_drive_present(&s->bios.drives[3].drive) ? 1 : 0)));
	dos_write8(s, DOS_BDA_SEGMENT, 0x96, 0x00);
}

/* Whether a boot record ends in 55h AAh, as a hard disk's must. */
static bool boot_signed(dd_view_u8 sector)
{
	dd_reader r = dd_reader_make(sector);
	dd_read_seek(&r, 510);
	const uint16_t signature = dd_read_u16le(&r);
	return !r.failed && signature == 0xaa55;
}

bool dos_bios_bootstrap(dos_machine* s)
{
	size_t drive_index = 0;
	dos_bios_drive* drive = dos_bios_drive_index(s->bios.boot_drive, &drive_index) ? &s->bios.drives[drive_index]
	                                                                               : NULL;
	uint8_t sector[DOS_SECTOR_SIZE];
	const dd_slice_u8 read = dos_slice_u8_make(sector, sizeof sector);
	// A hard disk's boot record has to end in 55AAh; the 5150 read a floppy's
	// first sector and ran it regardless.
	if (drive == NULL || !dos_drive_present(&drive->drive) ||
	    dd_file_read_exact(&drive->drive.reader, 0, read) != DD_OK ||
	    ((s->bios.boot_drive & 0x80) != 0 && !boot_signed(dd_slice_u8_view(read))))
	{
		char reason[64];
		snprintf(reason, sizeof reason, "nothing to boot in drive %02" PRIX8 "h", s->bios.boot_drive);
		dos_machine_fault(s, DD_NOT_FOUND, dd_string_cstr(reason));
		return false;
	}
	memcpy(s->memory + 0x7c00, sector, sizeof sector);
	dos_cpu_state* c = &s->cpu;
	dos_cpu_set_cs(c, 0);
	c->ip = 0x7c00;
	dos_cpu_set_ss(c, 0);
	dos_cpu_set_sp(c, 0x0400);
	dos_cpu_set_ds(c, 0);
	dos_cpu_set_es(c, 0);
	dos_cpu_set_dx(c, s->bios.boot_drive);
	c->flags = DOS_FLAG_IF | 0x0002;
	c->halted = false;
	c->prefix = false;
	c->repeating = false;
	c->segment_override = DOS_SEG_NONE;
	return true;
}

void dos_bios_push_key(dos_machine* s, uint8_t scancode, uint8_t ascii)
{
	const uint16_t tail = buffer_tail(s);
	const uint16_t next = next_slot(tail);
	if (next == buffer_head(s))
	{
		return; // buffer full, the BIOS just beeps
	}
	dos_write16(s, DOS_BDA_SEGMENT, tail, (uint16_t)((scancode << 8) | ascii));
	dos_write16(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_TAIL, next);
}

bool dos_bios_peek_key(dos_machine* s, uint16_t* key)
{
	const uint16_t head = buffer_head(s);
	if (head == buffer_tail(s))
	{
		return false;
	}
	*key = dos_read16(s, DOS_BDA_SEGMENT, head);
	return true;
}

bool dos_bios_pop_key(dos_machine* s, uint16_t* key)
{
	const uint16_t head = buffer_head(s);
	if (head == buffer_tail(s))
	{
		return false;
	}
	*key = dos_read16(s, DOS_BDA_SEGMENT, head);
	dos_write16(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_HEAD, next_slot(head));
	return true;
}

void dos_bios_retry_interrupt(dos_machine* s)
{
	// The stub was entered by an INT n instruction, so backing the return
	// address up by its two bytes makes the program ask again.
	const dos_cpu_state* c = &s->cpu;
	const uint32_t address = (((uint32_t)dos_cpu_ss(c) << 4) + dos_cpu_sp(c)) & 0xfffff;
	dos_mem_write16(s, address, (uint16_t)(dos_mem_read16(s, address) - 2));
}

void dos_bios_keyboard_interrupt(dos_machine* s)
{
	const uint8_t code = dos_kbd_read(s, 0x60);
	const bool release = (code & 0x80) != 0;
	const uint8_t make = (uint8_t)(code & 0x7f);
	uint8_t flags = dos_read8(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_FLAGS);

	switch (make)
	{
	case 0x2a: flags = (uint8_t)(release ? (flags & ~0x02) : (flags | 0x02)); break;
	case 0x36: flags = (uint8_t)(release ? (flags & ~0x01) : (flags | 0x01)); break;
	case 0x1d: flags = (uint8_t)(release ? (flags & ~0x04) : (flags | 0x04)); break;
	case 0x38: flags = (uint8_t)(release ? (flags & ~0x08) : (flags | 0x08)); break;
	case 0x3a:
		if (!release)
		{
			flags = (uint8_t)(flags ^ 0x40);
		}
		break;
	case 0x45:
		if (!release)
		{
			flags = (uint8_t)(flags ^ 0x20);
		}
		break;
	case 0x46:
		if (!release)
		{
			flags = (uint8_t)(flags ^ 0x10);
		}
		break;
	default: break;
	}
	dos_write8(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_FLAGS, flags);

	// Shift, Ctrl, Alt and the three locks only change the flags. A BIOS never
	// puts them in the buffer, where a program would read them as keys.
	switch (make)
	{
	case 0x1d:
	case 0x2a:
	case 0x36:
	case 0x38:
	case 0x3a:
	case 0x45:
	case 0x46: return;
	default: break;
	}
	if (release || make >= 0x59)
	{
		return;
	}

	const bool shift = (flags & 0x03) != 0;
	const bool control = (flags & 0x04) != 0;
	const bool alt = (flags & 0x08) != 0;
	const bool caps = (flags & 0x40) != 0;
	const bool num_lock = (flags & 0x20) != 0;

	uint8_t scancode = make;
	uint8_t ascii = (uint8_t)(shift ? ascii_shifted[make] : ascii_plain[make]);
	// The cursor pad shares its scancodes with the numeric keypad; without
	// NumLock those keys are extended keys with no character, Shift or not, so
	// Shift+Left stays an arrow. The keypad's minus and plus have no second
	// meaning and always type.
	if (!num_lock && make >= 0x47 && make <= 0x53 && make != 0x4a && make != 0x4e)
	{
		ascii = 0;
	}
	if (caps && ascii >= 'a' && ascii <= 'z')
	{
		ascii = (uint8_t)(ascii - 32);
	}
	else if (caps && shift && ascii >= 'A' && ascii <= 'Z')
	{
		ascii = (uint8_t)(ascii + 32);
	}

	// With a modifier held, a function key, and the cursor pad under Ctrl,
	// report codes of their own rather than the key's scancode: that is how a
	// program tells Shift+F1 from F1, or Ctrl+Left from Left.
	if (make >= 0x3b && make <= 0x44)
	{
		const uint8_t index = (uint8_t)(make - 0x3b);
		scancode = (uint8_t)(alt ? 0x68 + index : control ? 0x5e + index : shift ? 0x54 + index : make);
		ascii = 0;
	}
	else if (make == 0x57 || make == 0x58)
	{
		scancode = (uint8_t)((alt ? 0x8b : control ? 0x89 : shift ? 0x87 : 0x85) + make - 0x57);
		ascii = 0;
	}
	else if (alt)
	{
		if (make >= 0x02 && make <= 0x0d)
		{
			scancode = (uint8_t)(make + 0x76); // Alt+1 is 7800h
		}
		ascii = 0;
	}
	else if (control)
	{
		static const uint8_t control_pad[13] = {
			0x77, 0x8d, 0x84, 0x8e, 0x73, 0x8f, 0x74, 0x90, 0x75, 0x91, 0x76, 0x92, 0x93,
		};
		if (make >= 0x47 && make <= 0x53)
		{
			scancode = control_pad[make - 0x47];
			ascii = 0;
		}
		else if (ascii >= 'a' && ascii <= 'z')
		{
			ascii = (uint8_t)(ascii - 'a' + 1);
		}
		else if (ascii >= 'A' && ascii <= 'Z')
		{
			ascii = (uint8_t)(ascii - 'A' + 1);
		}
		else
		{
			switch (make)
			{
				// clang-format off
			case 0x01: ascii = 0x1b; break; // Esc
			case 0x07: ascii = 0x1e; break; // 6
			case 0x0c: ascii = 0x1f; break; // -
			case 0x0e: ascii = 0x7f; break; // Backspace
			case 0x0f: scancode = 0x94; ascii = 0; break; // Tab
			case 0x1a: ascii = 0x1b; break; // [
			case 0x1b: ascii = 0x1d; break; // ]
			case 0x1c: ascii = 0x0a; break; // Enter
			case 0x2b: ascii = 0x1c; break; // backslash
			case 0x37: scancode = 0x96; ascii = 0; break; // keypad *
			case 0x39: ascii = 0x20; break; // Space
			default: ascii = 0; break;
				// clang-format on
			}
		}
	}
	dos_bios_push_key(s, scancode, ascii);
}

static void video_interrupt(dos_machine* s)
{
	dos_cpu_state* c = &s->cpu;
	dos_vga_state* v = &s->vga;

	switch (dos_cpu_ah(c))
	{
	case 0x00: dos_vga_set_mode(s, dos_cpu_al(c)); break;

	case 0x01:
		v->cursor_start = (uint8_t)(dos_cpu_ch(c) & 0x1f);
		v->cursor_end = (uint8_t)(dos_cpu_cl(c) & 0x1f);
		v->cursor_visible = (dos_cpu_ch(c) & 0x20) == 0;
		break;

	case 0x02:
	{
		const uint8_t page = (uint8_t)(dos_cpu_bh(c) < 8 ? dos_cpu_bh(c) : 0);
		v->cursor_x[page] = dos_cpu_dl(c);
		v->cursor_y[page] = dos_cpu_dh(c);
		break;
	}

	case 0x03:
	{
		const uint8_t page = (uint8_t)(dos_cpu_bh(c) < 8 ? dos_cpu_bh(c) : 0);
		dos_cpu_set_ch(c, v->cursor_start);
		dos_cpu_set_cl(c, v->cursor_end);
		dos_cpu_set_dl(c, v->cursor_x[page]);
		dos_cpu_set_dh(c, v->cursor_y[page]);
		break;
	}

	case 0x05:
		v->page = (uint8_t)(dos_cpu_al(c) & 7);
		v->display_start = v->page * v->text_columns * v->text_rows;
		dos_write16(s, DOS_BDA_SEGMENT, 0x4e, (uint16_t)(v->page * v->text_columns * v->text_rows * 2));
		dos_write8(s, DOS_BDA_SEGMENT, 0x62, v->page);
		break;

	case 0x06:
		dos_vga_scroll_up(s, dos_cpu_al(c), dos_cpu_bh(c), dos_cpu_cl(c), dos_cpu_ch(c), dos_cpu_dl(c), dos_cpu_dh(c));
		break;

	case 0x07:
		// Scroll down: modelled as a clear of the window, whatever the lines
		// asked for, which is what programs use it for.
		dos_vga_scroll_up(s, 0, dos_cpu_bh(c), dos_cpu_cl(c), dos_cpu_ch(c), dos_cpu_dl(c), dos_cpu_dh(c));
		break;

	case 0x08:
	{
		const uint8_t page = (uint8_t)(dos_cpu_bh(c) < 8 ? dos_cpu_bh(c) : 0);
		const uint32_t cell = (v->display_start + v->cursor_y[page] * v->text_columns + v->cursor_x[page]) &
		                      (DOS_VGA_PLANE_SIZE - 1);
		dos_cpu_set_al(c, v->mem[cell * 4 + 0]);
		dos_cpu_set_ah(c, v->mem[cell * 4 + 1]);
		break;
	}

	case 0x09:
	case 0x0a:
	{
		const uint8_t page = (uint8_t)(dos_cpu_bh(c) < 8 ? dos_cpu_bh(c) : 0);
		const uint8_t x = v->cursor_x[page];
		const uint8_t y = v->cursor_y[page];
		const uint32_t count = dos_cpu_cx(c) == 0 ? 1u : dos_cpu_cx(c);
		for (uint32_t i = 0; i < count; ++i)
		{
			dos_vga_write_char(s, page, dos_cpu_al(c), dos_cpu_bl(c), dos_cpu_ah(c) == 0x09);
		}
		v->cursor_x[page] = x;
		v->cursor_y[page] = y;
		if (dos_host_present(&s->host))
		{
			dos_host_video_text(&s->host, dos_cpu_al(c));
		}
		break;
	}

	case 0x0b:
		if (dos_cpu_bh(c) == 0)
		{
			v->attr[0] = (uint8_t)(dos_cpu_bl(c) & 0x0f);
		}
		else
		{
			v->cga_color_select = (uint8_t)((v->cga_color_select & ~0x20) | ((dos_cpu_bl(c) & 1) << 5));
		}
		break;

	case 0x0c: dos_vga_set_pixel(s, dos_cpu_cx(c), dos_cpu_dx(c), dos_cpu_al(c)); break;

	case 0x0d: dos_cpu_set_al(c, dos_vga_get_pixel(s, dos_cpu_cx(c), dos_cpu_dx(c))); break;

	case 0x0e:
		dos_vga_write_char(s, v->page, dos_cpu_al(c), dos_cpu_bl(c), v->render_mode != DOS_VGA_RENDER_TEXT);
		if (dos_host_present(&s->host))
		{
			dos_host_video_text(&s->host, dos_cpu_al(c));
		}
		break;

	case 0x0f:
		dos_cpu_set_al(c, v->mode);
		dos_cpu_set_ah(c, (uint8_t)v->text_columns);
		dos_cpu_set_bh(c, v->page);
		break;

	case 0x10:
		switch (dos_cpu_al(c))
		{
		case 0x00: v->attr[dos_cpu_bl(c) & 0x1f] = dos_cpu_bh(c); break;
		case 0x01: v->attr[0x11] = dos_cpu_bh(c); break;
		case 0x02:
			for (uint16_t i = 0; i < 17; ++i)
			{
				v->attr[i] = dos_read8(s, dos_cpu_es(c), (uint16_t)(dos_cpu_dx(c) + i));
			}
			break;
		case 0x03: v->attr[0x10] = (uint8_t)((v->attr[0x10] & ~0x08) | ((dos_cpu_bl(c) & 1) << 3)); break;
		case 0x07: dos_cpu_set_bh(c, v->attr[dos_cpu_bl(c) & 0x1f]); break;
		case 0x08: dos_cpu_set_bh(c, v->attr[0x11]); break;
		case 0x10:
			v->dac[dos_cpu_bx(c) & 0xff][0] = (uint8_t)(dos_cpu_dh(c) & 0x3f);
			v->dac[dos_cpu_bx(c) & 0xff][1] = (uint8_t)(dos_cpu_ch(c) & 0x3f);
			v->dac[dos_cpu_bx(c) & 0xff][2] = (uint8_t)(dos_cpu_cl(c) & 0x3f);
			v->dirty = true;
			break;
		case 0x12:
			for (uint16_t i = 0; i < dos_cpu_cx(c); ++i)
			{
				const uint16_t entry = (uint16_t)(dos_cpu_bx(c) + i);
				if (entry > 255)
				{
					break;
				}
				for (uint16_t channel = 0; channel < 3; ++channel)
				{
					const uint16_t at = (uint16_t)(dos_cpu_dx(c) + i * 3 + channel);
					v->dac[entry][channel] = (uint8_t)(dos_read8(s, dos_cpu_es(c), at) & 0x3f);
				}
			}
			v->dirty = true;
			break;
		case 0x15:
			dos_cpu_set_dh(c, v->dac[dos_cpu_bx(c) & 0xff][0]);
			dos_cpu_set_ch(c, v->dac[dos_cpu_bx(c) & 0xff][1]);
			dos_cpu_set_cl(c, v->dac[dos_cpu_bx(c) & 0xff][2]);
			break;
		case 0x17:
			for (uint16_t i = 0; i < dos_cpu_cx(c); ++i)
			{
				const uint16_t entry = (uint16_t)(dos_cpu_bx(c) + i);
				if (entry > 255)
				{
					break;
				}
				for (uint16_t channel = 0; channel < 3; ++channel)
				{
					const uint16_t at = (uint16_t)(dos_cpu_dx(c) + i * 3 + channel);
					dos_write8(s, dos_cpu_es(c), at, v->dac[entry][channel]);
				}
			}
			break;
		default: break;
		}
		break;

	case 0x11:
		switch (dos_cpu_al(c))
		{
		case 0x00:
		case 0x10: // load user font
			for (uint16_t i = 0; i < dos_cpu_cx(c); ++i)
			{
				const size_t ch = (size_t)((dos_cpu_dx(c) + i) & 0xff);
				for (uint32_t row = 0; row < dos_cpu_bh(c) && row < 32; ++row)
				{
					const uint16_t at = (uint16_t)(dos_cpu_bp(c) + (uint32_t)i * dos_cpu_bh(c) + row);
					v->font[ch * 32 + row] = dos_read8(s, dos_cpu_es(c), at);
				}
			}
			break;
		case 0x01:
		case 0x11:
		case 0x04:
		case 0x14: // ROM 8x14 / 8x16
		case 0x02:
		case 0x12: // ROM 8x8
			for (size_t ch = 0; ch < 256; ++ch)
			{
				for (size_t row = 0; row < 8; ++row)
				{
					v->font[ch * 32 + row] = dos_rom_font_8x8[ch * 8 + row];
				}
			}
			v->char_height = 8;
			break;
		case 0x30:
			dos_cpu_set_es(c, DOS_CALLBACK_SEGMENT);
			dos_cpu_set_bp(c, 0);
			dos_cpu_set_cx(c, (uint16_t)v->char_height);
			dos_cpu_set_dl(c, (uint8_t)(v->text_rows - 1));
			break;
		default: break;
		}
		break;

	case 0x12:
		switch (dos_cpu_bl(c))
		{
		case 0x10:
			dos_cpu_set_bh(c, 0); // colour display
			dos_cpu_set_bl(c, 3); // 256 KiB of display memory
			dos_cpu_set_cx(c, 0x0009);
			break;
		case 0x30: dos_cpu_set_al(c, 0x12); break;
		case 0x31:
		case 0x32:
		case 0x33:
		case 0x34: dos_cpu_set_al(c, 0x12); break;
		default: dos_cpu_set_al(c, 0); break;
		}
		break;

	case 0x13:
	{
		const uint8_t page = (uint8_t)(dos_cpu_bh(c) < 8 ? dos_cpu_bh(c) : 0);
		const uint8_t saved_x = v->cursor_x[page];
		const uint8_t saved_y = v->cursor_y[page];
		v->cursor_x[page] = dos_cpu_dl(c);
		v->cursor_y[page] = dos_cpu_dh(c);
		uint8_t attribute = dos_cpu_bl(c);
		for (uint16_t i = 0; i < dos_cpu_cx(c); ++i)
		{
			uint8_t ch;
			if ((dos_cpu_al(c) & 2) != 0)
			{
				ch = dos_read8(s, dos_cpu_es(c), (uint16_t)(dos_cpu_bp(c) + i * 2));
				attribute = dos_read8(s, dos_cpu_es(c), (uint16_t)(dos_cpu_bp(c) + i * 2 + 1));
			}
			else
			{
				ch = dos_read8(s, dos_cpu_es(c), (uint16_t)(dos_cpu_bp(c) + i));
			}
			dos_vga_write_char(s, page, ch, attribute, true);
			if (dos_host_present(&s->host))
			{
				dos_host_video_text(&s->host, ch);
			}
		}
		if ((dos_cpu_al(c) & 1) == 0)
		{
			v->cursor_x[page] = saved_x;
			v->cursor_y[page] = saved_y;
		}
		break;
	}

	case 0x1a:
		dos_cpu_set_al(c, 0x1a);
		dos_cpu_set_bl(c, 0x08); // VGA with colour display
		dos_cpu_set_bh(c, 0x00);
		break;

	case 0x1b:
		// Functionality/state information: report a VGA with the current
		// mode, which is all any caller looks at.
		dos_write8(s, dos_cpu_es(c), (uint16_t)(dos_cpu_di(c) + 0x04), v->mode);
		dos_write16(s, dos_cpu_es(c), (uint16_t)(dos_cpu_di(c) + 0x05), (uint16_t)v->text_columns);
		dos_write8(s, dos_cpu_es(c), (uint16_t)(dos_cpu_di(c) + 0x22), (uint8_t)v->text_rows);
		dos_write16(s, dos_cpu_es(c), (uint16_t)(dos_cpu_di(c) + 0x23), (uint16_t)v->char_height);
		dos_cpu_set_al(c, 0x1b);
		break;

	case 0x4f: // VESA: not provided
		dos_cpu_set_ax(c, 0x0100);
		break;

	default: break;
	}
}

static void mouse_interrupt(dos_machine* s)
{
	dos_cpu_state* c = &s->cpu;
	dos_mouse_state* m = &s->bios.mouse;

	switch (dos_cpu_ax(c))
	{
	case 0x0000:
		*m = mouse_defaults();
		m->max_x = s->vga.width == 320 ? 639 : (int32_t)s->vga.width - 1;
		m->max_y = (int32_t)s->vga.height - 1;
		m->x = m->max_x / 2;
		m->y = m->max_y / 2;
		dos_cpu_set_ax(c, 0xffff);
		dos_cpu_set_bx(c, 2);
		break;
	case 0x0001:
		if (m->visible < 0)
		{
			++m->visible;
		}
		break;
	case 0x0002: --m->visible; break;
	case 0x0003:
		dos_cpu_set_bx(c, (uint16_t)m->buttons);
		dos_cpu_set_cx(c, (uint16_t)m->x);
		dos_cpu_set_dx(c, (uint16_t)m->y);
		break;
	case 0x0004:
		m->x = dos_cpu_cx(c);
		m->y = dos_cpu_dx(c);
		break;
	case 0x0005:
	{
		const uint32_t which = dos_cpu_bx(c) & 3u;
		const uint32_t button = which > 2 ? 0 : which;
		dos_cpu_set_ax(c, (uint16_t)m->buttons);
		dos_cpu_set_bx(c, (uint16_t)m->press_count[button]);
		dos_cpu_set_cx(c, (uint16_t)m->press_x[button]);
		dos_cpu_set_dx(c, (uint16_t)m->press_y[button]);
		m->press_count[button] = 0;
		break;
	}
	case 0x0006:
	{
		const uint32_t which = dos_cpu_bx(c) & 3u;
		const uint32_t button = which > 2 ? 0 : which;
		dos_cpu_set_ax(c, (uint16_t)m->buttons);
		dos_cpu_set_bx(c, (uint16_t)m->release_count[button]);
		dos_cpu_set_cx(c, (uint16_t)m->release_x[button]);
		dos_cpu_set_dx(c, (uint16_t)m->release_y[button]);
		m->release_count[button] = 0;
		break;
	}
	case 0x0007:
		m->min_x = (int16_t)dos_cpu_cx(c);
		m->max_x = (int16_t)dos_cpu_dx(c);
		break;
	case 0x0008:
		m->min_y = (int16_t)dos_cpu_cx(c);
		m->max_y = (int16_t)dos_cpu_dx(c);
		break;
	case 0x000b:
		dos_cpu_set_cx(c, (uint16_t)(int16_t)m->delta_x);
		dos_cpu_set_dx(c, (uint16_t)(int16_t)m->delta_y);
		m->delta_x = 0;
		m->delta_y = 0;
		break;
	case 0x000c:
		// The handler is kept for function 14h to give back; the driver never calls it.
		m->callback_mask = dos_cpu_cx(c);
		m->callback = ((uint32_t)dos_cpu_es(c) << 16) | dos_cpu_dx(c);
		break;
	case 0x000f:
		m->granularity_x = dos_cpu_cx(c) == 0 ? 8 : dos_cpu_cx(c);
		m->granularity_y = dos_cpu_dx(c) == 0 ? 16 : dos_cpu_dx(c);
		break;
	case 0x0014:
		dos_cpu_set_cx(c, m->callback_mask);
		dos_cpu_set_dx(c, (uint16_t)m->callback);
		dos_cpu_set_es(c, (uint16_t)(m->callback >> 16));
		break;
	case 0x0021:
		dos_cpu_set_ax(c, 0xffff);
		dos_cpu_set_bx(c, 2);
		break;
	case 0x0024:
		dos_cpu_set_ax(c, 0x0800); // driver version 8.00
		dos_cpu_set_bx(c, 0x0400); // PS/2 style
		dos_cpu_set_cx(c, 0x0000);
		break;
	default: break;
	}
}

static uint32_t read32(dos_machine* s, uint32_t address)
{
	return dos_mem_read16(s, address) | ((uint32_t)dos_mem_read16(s, address + 2) << 16);
}

static void write32(dos_machine* s, uint32_t address, uint32_t value)
{
	dos_mem_write16(s, address, (uint16_t)value);
	dos_mem_write16(s, address + 2, (uint16_t)(value >> 16));
}

// A drive's size in whole sectors.
static uint64_t drive_sectors(const dos_bios_drive* drive)
{
	return drive->drive.reader.size(drive->drive.reader.ctx) / DOS_SECTOR_SIZE;
}

// Writes one sector at lba; a drive with no writer is write-protected.
static dd_status drive_write(const dos_bios_drive* drive, uint64_t lba, dd_view_u8 sector)
{
	const dd_file_writer* w = &drive->drive.writer;
	return w->write_at != NULL ? w->write_at(w->ctx, lba * DOS_SECTOR_SIZE, sector) : DD_REFUSED;
}

static uint32_t floppy_count(const dos_machine* s)
{
	return ((s->bios.equipment >> 6) & 3u) + 1;
}

static uint32_t hard_disk_count(const dos_machine* s)
{
	return (dos_drive_present(&s->bios.drives[2].drive) ? 1u : 0u) +
	       (dos_drive_present(&s->bios.drives[3].drive) ? 1u : 0u);
}

// AH=02h-05h's address: CH holds the cylinder's low eight bits, CL the
// sector and the cylinder's top two, DH the head.
static bool chs_to_lba(const dos_bios_drive* drive, const dos_cpu_state* c, uint64_t* lba)
{
	const dos_drive_geometry* g = &drive->geometry;
	const uint32_t cylinder = dos_cpu_ch(c) | ((uint32_t)(dos_cpu_cl(c) & 0xc0) << 2);
	const uint32_t sector = dos_cpu_cl(c) & 0x3fu;
	if (sector == 0 || sector > g->sectors_per_track || (uint32_t)dos_cpu_dh(c) >= g->heads || cylinder >= g->cylinders)
	{
		return false;
	}
	*lba = ((uint64_t)cylinder * g->heads + dos_cpu_dh(c)) * g->sectors_per_track + sector - 1;
	return true;
}

// Moves sectors between a drive and memory one at a time, so a transfer
// that runs off the end of the disk stops where it does. Returns the
// status INT 13h reports.
static uint8_t transfer(dos_machine* s, dos_bios_drive* drive, bool write, bool verify, uint64_t lba, uint32_t count,
                        uint32_t address, uint32_t* done)
{
	uint8_t sector[DOS_SECTOR_SIZE];
	const uint64_t total = drive_sectors(drive);
	for (*done = 0; *done < count; ++*done, ++lba, address += DOS_SECTOR_SIZE)
	{
		if (lba >= total)
		{
			return 0x04; // sector not found
		}
		if (verify)
		{
			continue;
		}
		if (write)
		{
			for (uint32_t i = 0; i < DOS_SECTOR_SIZE; ++i)
			{
				sector[i] = dos_mem_read8(s, address + i);
			}
			if (drive_write(drive, lba, dos_view_u8_make(sector, DOS_SECTOR_SIZE)) != DD_OK)
			{
				return 0xcc; // write fault
			}
		}
		else
		{
			if (dd_file_read_exact(&drive->drive.reader, lba * DOS_SECTOR_SIZE,
			                       dos_slice_u8_make(sector, DOS_SECTOR_SIZE)) != DD_OK)
			{
				return 0x10; // uncorrectable error
			}
			for (uint32_t i = 0; i < DOS_SECTOR_SIZE; ++i)
			{
				dos_mem_write8(s, address + i, sector[i]);
			}
		}
	}
	return 0;
}

static void disk_finish(dos_machine* s, dos_bios_drive* drive, bool hard, uint8_t status)
{
	dos_cpu_set_ah(&s->cpu, status);
	set_carry(s, status != 0);
	if (drive != NULL)
	{
		drive->status = status;
	}
	dos_write8(s, DOS_BDA_SEGMENT, (uint16_t)(hard ? 0x74 : 0x41), status);
}

// INT 13h in boot mode. The floppies are an XT's - no change line, AH=08h
// answered - and the hard disks what an XT-IDE card's BIOS offers: CHS,
// plus the LBA calls on a drive that has them.
static void disk_interrupt(dos_machine* s)
{
	dos_cpu_state* c = &s->cpu;
	// Whatever the caller's flags, interrupts are on when INT 13h returns:
	// the IBM PC's BIOS turns them on and returns with RET 2, throwing the
	// caller's flags away, and the XT-IDE Universal BIOS sets IF in those it
	// returns. IO.SYS's hook calls INT 13h with interrupts off and passes
	// the flags it gets on to DOS, which would otherwise run on without
	// them, losing timer ticks, after every disk access.
	dos_cpu_set_iret_flag(s, DOS_FLAG_IF, true);
	const uint8_t function = dos_cpu_ah(c);
	const bool hard = (dos_cpu_dl(c) & 0x80) != 0;
	size_t drive_index = 0;
	const bool numbered = dos_bios_drive_index(dos_cpu_dl(c), &drive_index);
	dos_bios_drive* drive = numbered && dos_drive_present(&s->bios.drives[drive_index].drive)
	                            ? &s->bios.drives[drive_index]
	                            : NULL;
	const bool extended = hard && drive != NULL && drive->extensions;
	// A floppy drive with nothing in it times out; a drive that is not
	// there at all is a bad command.
	const uint8_t absent = (uint8_t)(!hard && numbered && drive_index < floppy_count(s) ? 0x80 : 0x01);

	switch (function)
	{
	case 0x00:
	case 0x0d:
	case 0x11: // reset, reset hard disk, recalibrate
		disk_finish(s, drive, hard, 0);
		return;

	case 0x01:
	{
		const uint16_t bda = (uint16_t)(hard ? 0x74 : 0x41);
		disk_finish(s, drive, hard, (uint8_t)(drive != NULL ? drive->status : dos_read8(s, DOS_BDA_SEGMENT, bda)));
		return;
	}

	case 0x02:
	case 0x03:
	case 0x04: // read, write, verify
	{
		if (drive == NULL)
		{
			disk_finish(s, drive, hard, absent);
			return;
		}
		uint64_t lba = 0;
		const uint8_t count = dos_cpu_al(c);
		if (count == 0)
		{
			disk_finish(s, drive, hard, 0x01);
			return;
		}
		if (!chs_to_lba(drive, c, &lba))
		{
			dos_cpu_set_al(c, 0);
			disk_finish(s, drive, hard, 0x04);
			return;
		}
		uint32_t done = 0;
		const uint8_t status = transfer(s, drive, function == 0x03, function == 0x04, lba, count,
		                                dos_linear_address(dos_cpu_es(c), dos_cpu_bx(c)), &done);
		dos_cpu_set_al(c, (uint8_t)done);
		disk_finish(s, drive, hard, status);
		return;
	}

	case 0x05: // format a track: a floppy's sectors come back filled with F6h, a hard disk's with zeros
	{
		if (drive == NULL)
		{
			disk_finish(s, drive, hard, absent);
			return;
		}
		const dos_drive_geometry* g = &drive->geometry;
		// A hard disk's cylinder has ten bits, the top two in CL's; a floppy's fits CH.
		const uint32_t cylinder = dos_cpu_ch(c) | (hard ? (uint32_t)(dos_cpu_cl(c) & 0xc0) << 2 : 0u);
		if (cylinder >= g->cylinders || (uint32_t)dos_cpu_dh(c) >= g->heads)
		{
			disk_finish(s, drive, hard, 0x04);
			return;
		}
		uint8_t filled[DOS_SECTOR_SIZE];
		memset(filled, hard ? 0x00 : 0xf6, sizeof filled);
		const uint64_t first = ((uint64_t)cylinder * g->heads + dos_cpu_dh(c)) * g->sectors_per_track;
		const uint64_t total = drive_sectors(drive);
		for (uint32_t i = 0; i < g->sectors_per_track; ++i)
		{
			if (first + i >= total)
			{
				disk_finish(s, drive, hard, 0x04);
				return;
			}
			if (drive_write(drive, first + i, dos_view_u8_make(filled, DOS_SECTOR_SIZE)) != DD_OK)
			{
				disk_finish(s, drive, hard, 0xcc);
				return;
			}
		}
		disk_finish(s, drive, hard, 0);
		return;
	}

	case 0x08: // drive parameters
	{
		if (drive == NULL && (hard || absent == 0x01))
		{
			dos_cpu_set_dl(c, (uint8_t)(hard ? hard_disk_count(s) : floppy_count(s)));
			disk_finish(s, drive, hard, (uint8_t)(hard ? 0x07 : 0x01));
			return;
		}
		const dos_drive_geometry g = drive != NULL ? drive->geometry : (dos_drive_geometry){40, 2, 9};
		const uint32_t cylinders = g.cylinders < 1024 ? g.cylinders : 1024;
		const uint32_t last = cylinders - 1;
		dos_cpu_set_ch(c, (uint8_t)last);
		dos_cpu_set_cl(c, (uint8_t)((g.sectors_per_track & 0x3f) | ((last >> 2) & 0xc0)));
		dos_cpu_set_dh(c, (uint8_t)(g.heads - 1));
		dos_cpu_set_al(c, 0);
		if (hard)
		{
			dos_cpu_set_dl(c, (uint8_t)hard_disk_count(s));
		}
		else
		{
			const uint32_t sectors = g.cylinders * g.heads * g.sectors_per_track;
			const uint16_t drive_type = sectors == 2400   ? 2
			                            : sectors == 1440 ? 3
			                            : sectors == 2880 ? 4
			                            : sectors == 5760 ? 6
			                                              : 1;
			dos_cpu_set_bx(c, drive_type);
			dos_cpu_set_dl(c, (uint8_t)floppy_count(s));
			dos_cpu_set_es(c, 0xf000);
			dos_cpu_set_di(c, rom_diskette_table);
		}
		disk_finish(s, drive, hard, 0);
		return;
	}

	case 0x0c:
	case 0x10:
	case 0x14: // seek, test ready, controller diagnostic
		disk_finish(s, drive, hard, (uint8_t)(hard ? (drive != NULL ? 0 : 0x01) : 0x01));
		return;

	case 0x15: // drive type, which reports in AH rather than a status
		if (hard && drive != NULL)
		{
			const dos_drive_geometry* g = &drive->geometry;
			const uint64_t device_sectors = drive_sectors(drive);
			const uint64_t chs_sectors = (uint64_t)g->cylinders * g->heads * g->sectors_per_track;
			const uint64_t sectors = device_sectors < chs_sectors ? device_sectors : chs_sectors;
			const uint32_t reported = (uint32_t)(sectors < 0xffffffffu ? sectors : 0xffffffffu);
			dos_cpu_set_cx(c, (uint16_t)(reported >> 16));
			dos_cpu_set_dx(c, (uint16_t)reported);
			dos_cpu_set_ah(c, 0x03);
		}
		else
		{
			dos_cpu_set_ah(c, (uint8_t)(!hard && absent == 0x80 ? 0x01 : 0x00));
		}
		set_carry(s, false);
		return;

	case 0x41: // are the LBA calls there?
		if (extended && dos_cpu_bx(c) == 0x55aa)
		{
			dos_cpu_set_bx(c, 0xaa55);
			dos_cpu_set_ah(c, 0x21);   // EDD 1.1
			dos_cpu_set_cx(c, 0x0001); // the fixed disk access calls: 42h-44h, 47h and 48h
			set_carry(s, false);
			return;
		}
		disk_finish(s, drive, hard, 0x01);
		return;

	case 0x42:
	case 0x43:
	case 0x44:
	case 0x47: // read, write, verify, seek by LBA
	{
		// DS:SI is the disk address packet: its size, a count of sectors,
		// the buffer and the first sector. The count comes back as done.
		const uint32_t packet = dos_linear_address(dos_cpu_ds(c), dos_cpu_si(c));
		if (!extended || dos_mem_read8(s, packet) < 0x10)
		{
			disk_finish(s, drive, hard, 0x01);
			return;
		}
		const uint64_t lba = read32(s, packet + 8) | ((uint64_t)read32(s, packet + 12) << 32);
		if (function == 0x47)
		{
			disk_finish(s, drive, hard, (uint8_t)(lba < drive_sectors(drive) ? 0 : 0x04));
			return;
		}
		const uint32_t buffer = dos_linear_address(dos_mem_read16(s, packet + 6), dos_mem_read16(s, packet + 4));
		// EDD 1.1 allows 127 sectors a call, and the XT-IDE Universal
		// BIOS refuses more - or none - so DOS has to split its transfers.
		const uint32_t count = dos_mem_read16(s, packet + 2);
		if (count == 0 || count > 127)
		{
			dos_mem_write16(s, packet + 2, 0);
			disk_finish(s, drive, hard, 0x01);
			return;
		}
		uint32_t done = 0;
		const uint8_t status = transfer(s, drive, function == 0x43, function == 0x44, lba, count, buffer, &done);
		dos_mem_write16(s, packet + 2, (uint16_t)done);
		disk_finish(s, drive, hard, status);
		return;
	}

	case 0x48: // drive parameters by LBA
	{
		const uint32_t buffer = dos_linear_address(dos_cpu_ds(c), dos_cpu_si(c));
		if (!extended || dos_mem_read16(s, buffer) < 0x1a)
		{
			disk_finish(s, drive, hard, 0x01);
			return;
		}
		const uint64_t total = drive_sectors(drive);
		const dos_drive_geometry* g = &drive->geometry;
		// Beyond what CHS can reach the geometry means nothing, and EDD
		// says so with bit 1 clear and the largest values instead.
		const bool chs = total <= UINT64_C(16383) * 16 * 63;
		dos_mem_write16(s, buffer, 0x1a);
		dos_mem_write16(s, buffer + 2, (uint16_t)(chs ? 0x0002 : 0x0000));
		write32(s, buffer + 4, chs ? g->cylinders : 16383);
		write32(s, buffer + 8, chs ? g->heads : 16);
		write32(s, buffer + 12, chs ? g->sectors_per_track : 63);
		write32(s, buffer + 16, (uint32_t)total);
		write32(s, buffer + 20, (uint32_t)(total >> 32));
		dos_mem_write16(s, buffer + 24, 512);
		disk_finish(s, drive, hard, 0);
		return;
	}

	default: // 09h-0Bh, 16h-18h and the rest: not on a 5150 or an XT-IDE card
		disk_finish(s, drive, hard, 0x01);
		return;
	}
}

// A value of 0 to 99 as two BCD digits.
static uint8_t bcd(uint32_t value)
{
	return (uint8_t)(((value / 10) << 4) | (value % 10));
}

bool dos_bios_interrupt(dos_machine* s, uint8_t vector)
{
	dos_cpu_state* c = &s->cpu;

	switch (vector)
	{
	case 0x08:
	{
		// The timer tick. The stub that calls us chains on to INT 1Ch and only
		// then acknowledges the interrupt, as the real BIOS handler does.
		const uint32_t ticks = dos_mem_read16(s, 0x46c) | ((uint32_t)dos_mem_read16(s, 0x46e) << 16);
		const uint32_t next = ticks + 1;
		dos_mem_write16(s, 0x46c, (uint16_t)next);
		dos_mem_write16(s, 0x46e, (uint16_t)(next >> 16));
		s->bios.ticks = next;
		return true;
	}

	case 0x09:
		dos_bios_keyboard_interrupt(s);
		dos_pic_write(s, 0x20, 0x20);
		return true;

	case 0x10: video_interrupt(s); return true;

	case 0x11: dos_cpu_set_ax(c, s->bios.equipment); return true;

	case 0x12: dos_cpu_set_ax(c, s->bios.memory_kb); return true;

	case 0x13:
		if (s->boot_mode)
		{
			disk_interrupt(s);
			return true;
		}
		// No disk hardware. Reset succeeds, everything else reports "invalid
		// command" so that copy-protection code fails cleanly.
		if (dos_cpu_ah(c) == 0x00)
		{
			dos_cpu_set_ah(c, 0);
			set_carry(s, false);
		}
		else
		{
			dos_cpu_set_ah(c, 0x01);
			set_carry(s, true);
		}
		return true;

	case 0x15:
		switch (dos_cpu_ah(c))
		{
		case 0x86: // wait, in microseconds
			set_carry(s, false);
			return true;
		case 0x88: // extended memory size
			dos_cpu_set_ax(c, 0);
			set_carry(s, false);
			return true;
		case 0xc0: // system configuration
			dos_cpu_set_ah(c, 0x86);
			set_carry(s, true);
			return true;
		default:
			dos_cpu_set_ah(c, 0x86);
			set_carry(s, true);
			return true;
		}

	case 0x16:
		switch (dos_cpu_ah(c))
		{
		case 0x00:
		case 0x10:
		{
			uint16_t key = 0;
			if (!dos_bios_pop_key(s, &key))
			{
				dos_bios_retry_interrupt(s);
				return true;
			}
			dos_cpu_set_ax(c, key);
			return true;
		}
		case 0x01:
		case 0x11:
		{
			uint16_t key = 0;
			if (!dos_bios_peek_key(s, &key))
			{
				set_zero(s, true);
				dos_cpu_set_ax(c, 0);
				return true;
			}
			set_zero(s, false);
			dos_cpu_set_ax(c, key);
			return true;
		}
		case 0x02:
		case 0x12:
			dos_cpu_set_al(c, dos_read8(s, DOS_BDA_SEGMENT, DOS_BDA_KEYBOARD_FLAGS));
			if (dos_cpu_ah(c) == 0x12)
			{
				dos_cpu_set_ah(c, dos_read8(s, DOS_BDA_SEGMENT, 0x18));
			}
			return true;
		case 0x05:
			dos_bios_push_key(s, dos_cpu_ch(c), dos_cpu_cl(c));
			dos_cpu_set_al(c, 0);
			return true;
		case 0x03: return true;
		default: return true;
		}

	case 0x1a:
		switch (dos_cpu_ah(c))
		{
		case 0x00:
		{
			const uint32_t ticks = dos_mem_read16(s, 0x46c) | ((uint32_t)dos_mem_read16(s, 0x46e) << 16);
			dos_cpu_set_cx(c, (uint16_t)(ticks >> 16));
			dos_cpu_set_dx(c, (uint16_t)ticks);
			dos_cpu_set_al(c, dos_read8(s, DOS_BDA_SEGMENT, 0x70));
			dos_write8(s, DOS_BDA_SEGMENT, 0x70, 0);
			return true;
		}
		case 0x01:
			dos_mem_write16(s, 0x46c, dos_cpu_dx(c));
			dos_mem_write16(s, 0x46e, dos_cpu_cx(c));
			return true;
		case 0x02:
		case 0x04:
		{
			// A 5150 has no clock chip; DOS asks the user instead.
			if (s->boot_mode)
			{
				dos_cpu_set_ah(c, 0x86);
				set_carry(s, true);
				return true;
			}
			dos_wall_time now = {.year = 1990, .month = 1, .day = 1, .weekday = 1};
			if (dos_host_present(&s->host))
			{
				s->host.clock(s->host.ctx, &now);
			}
			if (dos_cpu_ah(c) == 0x02)
			{
				dos_cpu_set_ch(c, bcd(now.hour));
				dos_cpu_set_cl(c, bcd(now.minute));
				dos_cpu_set_dh(c, bcd(now.second));
				dos_cpu_set_dl(c, 0);
			}
			else
			{
				dos_cpu_set_ch(c, bcd(now.year / 100));
				dos_cpu_set_cl(c, bcd(now.year % 100));
				dos_cpu_set_dh(c, bcd(now.month));
				dos_cpu_set_dl(c, bcd(now.day));
			}
			set_carry(s, false);
			return true;
		}
		default: set_carry(s, true); return true;
		}

	case 0x19:
		if (!s->boot_mode)
		{
			return false;
		}
		(void)dos_bios_bootstrap(s); // nothing to boot stops the machine, which says why
		return true;

	case 0x33: mouse_interrupt(s); return true;

	default: return false;
	}
}
