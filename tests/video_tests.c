/* libdos by Zac Walker
 *
 * What the machine shows, plays and is typed at: the display adapter's modes, planes, text and cursor; the AdLib and
 * the PC speaker; and keys travelling from the host through the keyboard controller, IRQ 1 and the BIOS. */

#include "machine-state.h"

#include "suites.h"
#include "support.h"

#include <string.h>

static void test_adapter(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}

	/* Mode 13h: 320 x 200, linear memory, rendered through the DAC. */
	dos_vga_set_mode(m, 0x13);
	DD_EXPECT_EQ_I64(t, 320, m->vga.width);
	DD_EXPECT_EQ_I64(t, 200, m->vga.height);
	dos_mem_write8(m, 0xa0000 + 100, 42);
	DD_EXPECT_EQ_U64(t, 42, dos_mem_read8(m, 0xa0000 + 100));
	m->vga.dac[42][0] = 63;
	m->vga.dac[42][1] = 0;
	m->vga.dac[42][2] = 0;
	dos_vga_render(m);
	DD_EXPECT_EQ_U64(t, 0xff0000, m->vga.framebuffer[100]);

	/* Mode 12h: a pixel through the planar path - map mask 0Fh, bit mask 80h, set/reset on all four planes - and the
	   bit mask limits the write to one pixel. */
	dos_vga_set_mode(m, 0x12);
	DD_EXPECT_EQ_I64(t, 640, m->vga.width);
	dos_io_write8(m, 0x3c4, 0x02);
	dos_io_write8(m, 0x3c5, 0x0f);
	dos_io_write8(m, 0x3ce, 0x08);
	dos_io_write8(m, 0x3cf, 0x80);
	dos_io_write8(m, 0x3ce, 0x00);
	dos_io_write8(m, 0x3cf, 0x0f);
	dos_io_write8(m, 0x3ce, 0x01);
	dos_io_write8(m, 0x3cf, 0x0f);
	(void)dos_mem_read8(m, 0xa0000); /* loads the latches */
	dos_mem_write8(m, 0xa0000, 0xff);
	DD_EXPECT_EQ_U64(t, 15, dos_vga_get_pixel(m, 0, 0));
	DD_EXPECT_EQ_U64(t, 0, dos_vga_get_pixel(m, 1, 0));

	/* Text mode writes the character to plane 0 and the attribute to plane 1, and the cursor advances. */
	dos_vga_set_mode(m, 0x03);
	dos_vga_write_char(m, 0, 'A', 0x07, true);
	DD_EXPECT_EQ_U64(t, 'A', m->vga.mem[0]);
	DD_EXPECT_EQ_U64(t, 0x07, m->vga.mem[1]);
	DD_EXPECT_EQ_U64(t, 1, m->vga.cursor_x[0]);

	/* CRTC register 0Ah bit 5 hides the cursor, and clear shows it. */
	dos_io_write8(m, 0x3d4, 0x0a);
	dos_io_write8(m, 0x3d5, 0x26);
	DD_EXPECT(t, !m->vga.cursor_visible && m->vga.cursor_start == 6);
	dos_io_write8(m, 0x3d5, 0x06);
	DD_EXPECT(t, m->vga.cursor_visible);

	/* dos_vga_reset clears the register state and keeps render_enabled, which is the host's setting. */
	m->vga.attr_flipflop = true;
	m->vga.cga_color_select = 0x3f;
	m->vga.render_enabled = false;
	dos_vga_reset(&m->vga);
	DD_EXPECT(t, !m->vga.attr_flipflop && m->vga.cga_color_select == 0 && !m->vga.render_enabled);
	dos_test_machine_free(t, m);
}

/* The loudest sample a frame's audio holds. */
static int32_t loudest(dos_machine* m)
{
	int16_t samples[735];
	memset(samples, 0, sizeof samples);
	dd_slice_i16 out;
	out.p = samples;
	out.len = sizeof samples / sizeof samples[0];
	dos_machine_generate_audio(m, out);
	int32_t peak = 0;
	for (size_t i = 0; i < out.len; ++i)
	{
		peak = samples[i] > peak ? samples[i] : peak;
	}
	return peak;
}

/* Gates the PC speaker on at a tone from channel 2. */
static void speaker_on(dos_machine* m)
{
	dos_io_write8(m, 0x43, 0xb6);
	dos_io_write8(m, 0x42, 0x00);
	dos_io_write8(m, 0x42, 0x10);
	dos_io_write8(m, 0x61, 0x03);
	m->cycles += 100000;
}

static void test_sound(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_machine_set_audio_enabled(m, true);

	/* An AdLib answers the detection sequence: timer 1 started, the status read. */
	dos_io_write8(m, 0x388, 0x04);
	dos_io_write8(m, 0x389, 0x60);
	dos_io_write8(m, 0x388, 0x04);
	dos_io_write8(m, 0x389, 0x21);
	DD_EXPECT_EQ_U64(t, 0xc0, dos_io_read8(m, 0x388));

	/* A note on channel 0 is audible after a key-on. */
	// clang-format off
	static const uint8_t writes[][2] = {
		{0x20, 0x01}, {0x23, 0x01}, {0x40, 0x10}, {0x43, 0x00},
		{0x60, 0xf0}, {0x63, 0xf0}, {0x80, 0x77}, {0x83, 0x77},
		{0xa0, 0x98}, {0xb0, 0x31}, {0xc0, 0x01},
	};
	// clang-format on
	for (size_t i = 0; i < sizeof writes / sizeof writes[0]; ++i)
	{
		dos_io_write8(m, 0x388, writes[i][0]);
		dos_io_write8(m, 0x389, writes[i][1]);
	}
	m->cycles += 100000;
	DD_EXPECT(t, loudest(m) > 200);

	/* The PC speaker is audible when gated on. */
	speaker_on(m);
	DD_EXPECT(t, loudest(m) > 200);

	/* Audio is the host's setting: a reset keeps it, and the speaker still sounds after one. */
	dos_machine_reset(m);
	DD_EXPECT(t, m->sound.enabled);
	speaker_on(m);
	DD_EXPECT(t, loudest(m) > 200);
	dos_test_machine_free(t, m);
}

/* Typing at the prompt reaches the shell through the keyboard controller. */
static void test_keyboard_shell(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_machine_start_shell(m);
	static const dos_machine_key typed[] = {DOS_KEY_V, DOS_KEY_E, DOS_KEY_R, DOS_KEY_ENTER};
	for (size_t i = 0; i < sizeof typed / sizeof typed[0]; ++i)
	{
		dos_test_press(m, typed[i], 0);
	}
	dos_test_frames(m, 4);
	DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "DOS 5.00"));
	dos_test_machine_free(t, m);
}

/* A running program waits in INT 16h for a key, and reads it through INT 9 once it comes: mov ah,0 / int 16h /
   mov dl,al / mov ah,2 / int 21h / exit. */
static void test_keyboard_program(dd_test* t)
{
	// clang-format off
	static const uint8_t com[] = {
		0xb4, 0x00, 0xcd, 0x16, 0x88, 0xc2, 0xb4, 0x02, 0xcd, 0x21,
		0xb8, 0x00, 0x4c, 0xcd, 0x21
	};
	// clang-format on
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(com, sizeof com), dos_test_str("C:\\KEY.COM"),
	                                         dos_test_str(""), NULL));
	dos_test_frames(m, 1);
	DD_EXPECT(t, !dos_machine_exited(m));
	dos_machine_key_down(m, DOS_KEY_A);
	dos_machine_key_up(m, DOS_KEY_A);
	dos_test_frames_until_exit(m, 4);
	DD_EXPECT(t, dos_machine_exited(m));
	DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "a"));
	dos_test_machine_free(t, m);
}

/* What the BIOS buffers for key pressed with held down: the single word a program reads back, 0 for none, FFFFh for
   several. */
static uint32_t press_word(dos_machine* m, dos_machine_key held, dos_machine_key key)
{
	if (held != DOS_KEY_NONE)
	{
		dos_machine_key_down(m, held);
	}
	dos_machine_key_down(m, key);
	dos_machine_key_up(m, key);
	if (held != DOS_KEY_NONE)
	{
		dos_machine_key_up(m, held);
	}
	while (m->kbd.queue_count > 0)
	{
		dos_bios_keyboard_interrupt(m);
	}
	uint16_t word = 0;
	uint32_t found = 0;
	uint32_t count = 0;
	while (dos_bios_pop_key(m, &word))
	{
		found = word;
		++count;
	}
	return count > 1 ? 0xffffu : found;
}

static void test_keyboard_modifiers(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	const dos_machine_key none = DOS_KEY_NONE;
	const dos_machine_key shift = DOS_KEY_LEFT_SHIFT;
	const dos_machine_key ctrl = DOS_KEY_LEFT_CTRL;
	const dos_machine_key alt = DOS_KEY_LEFT_ALT;
	DD_EXPECT_EQ_U64(t, 0, press_word(m, none, DOS_KEY_LEFT_SHIFT));       /* Shift alone puts nothing in the buffer */
	DD_EXPECT_EQ_U64(t, 0x1e41, press_word(m, shift, DOS_KEY_A));          /* Shift+A is one key, not two */
	DD_EXPECT_EQ_U64(t, 0x2e03, press_word(m, ctrl, DOS_KEY_C));           /* Ctrl+C */
	DD_EXPECT_EQ_U64(t, 0x1c0a, press_word(m, ctrl, DOS_KEY_ENTER));       /* Ctrl+Enter is a line feed */
	DD_EXPECT_EQ_U64(t, 0x2d00, press_word(m, alt, DOS_KEY_X));            /* Alt+X has no character */
	DD_EXPECT_EQ_U64(t, 0x7800, press_word(m, alt, DOS_KEY_NUM1));         /* Alt+1 */
	DD_EXPECT_EQ_U64(t, 0x3b00, press_word(m, none, DOS_KEY_F1));          /* F1 */
	DD_EXPECT_EQ_U64(t, 0x5400, press_word(m, shift, DOS_KEY_F1));         /* Shift+F1 */
	DD_EXPECT_EQ_U64(t, 0x5e00, press_word(m, ctrl, DOS_KEY_F1));          /* Ctrl+F1 */
	DD_EXPECT_EQ_U64(t, 0x7100, press_word(m, alt, DOS_KEY_F10));          /* Alt+F10 */
	DD_EXPECT_EQ_U64(t, 0x8600, press_word(m, none, DOS_KEY_F12));         /* F12 */
	DD_EXPECT_EQ_U64(t, 0x7300, press_word(m, ctrl, DOS_KEY_LEFT));        /* Ctrl+Left */
	DD_EXPECT_EQ_U64(t, 0x7600, press_word(m, ctrl, DOS_KEY_PAGE_DOWN));   /* Ctrl+PgDn */
	DD_EXPECT_EQ_U64(t, 0x4e2b, press_word(m, none, DOS_KEY_KEYPAD_PLUS)); /* keypad + without NumLock */
	DD_EXPECT_EQ_U64(t, 0x4700, press_word(m, none, DOS_KEY_KEYPAD7));     /* keypad 7 without NumLock is Home */
	DD_EXPECT_EQ_U64(t, 0x4b00, press_word(m, shift, DOS_KEY_LEFT));       /* Shift+Left is still an arrow */
	DD_EXPECT_EQ_U64(t, 0, press_word(m, none, DOS_KEY_CAPS_LOCK));        /* Caps Lock puts nothing in the buffer */
	DD_EXPECT_EQ_U64(t, 0x1051, press_word(m, none, DOS_KEY_Q));           /* Caps Lock makes letters capitals */
	dos_test_machine_free(t, m);
}

static const dd_test_case cases[] = {
	{"adapter", test_adapter},
	{"sound", test_sound},
	{"keyboard_shell", test_keyboard_shell},
	{"keyboard_program", test_keyboard_program},
	{"keyboard_modifiers", test_keyboard_modifiers},
};

const dd_test_suite dos_video_suite = {"video", cases, sizeof cases / sizeof cases[0]};
