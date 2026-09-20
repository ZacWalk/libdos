/* libdos by Zac Walker
 *
 * dui's suite: the picture's layout, the keys' mapping, and the agent's key queue and wait records as functions; then
 * the app itself, run headless through the platform's loop a pass at a time - its window out of sight, silent, its log
 * in memory - for the frames it runs and presents, the picture where the layout puts it, a key whose release another
 * window took, the commands' keys before the machine's, Alt for the machine, the mouse's buttons, a file that is not a
 * DOS program refused, -r with a program kept outside the drive, -test's own check, and the window's closing ending
 * the run. A run takes its memory from the test's tally, locked, since the platform allocates on its threads too. */

#include "dui.h"

#include "dd_test.h"
#include "scratch.h"

#include "libdesktop/sys/file.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/time.h"

#include <string.h>

enum
{
	/* How long a run is given to show what a test waits for, in milliseconds. */
	PATIENCE_MS = 20000,
	/* The frames a run is given before it is looked at, as -test gives it. */
	SETTLE_FRAMES = DUI_CHECK_FRAMES,
	/* The lit pixels of the picture looked for in the window's frame. */
	SAMPLES = 8
};

/* ---- Running dui -------------------------------------------------------------------------------------------------- */

static sys_mutex dui_tally_lock;

static void tally_lock(void* ctx)
{
	sys_mutex_lock_exclusive((sys_mutex*)ctx);
}

static void tally_unlock(void* ctx)
{
	sys_mutex_unlock_exclusive((sys_mutex*)ctx);
}

static void tally_alone(dd_test* t)
{
	t->tally.lock = NULL;
	t->tally.unlock = NULL;
	t->tally.lock_ctx = NULL;
}

/* A headless run over the command line args, program first, its memory the test's: false, with the test failed, where it
   does not begin. args must outlive the run. */
static bool begin(dd_test* t, dd_view_string args)
{
	pf_config config;
	pf_app callbacks;
	t->tally.lock = tally_lock;
	t->tally.unlock = tally_unlock;
	t->tally.lock_ctx = &dui_tally_lock;
	config = dui_config(t->alloc, args, true);
	callbacks = dui_callbacks();
	if (!DD_EXPECT_OK(t, pf_begin(&config, &callbacks)))
	{
		tally_alone(t);
		return false;
	}
	return true;
}

static int end(dd_test* t)
{
	const int code = pf_end();
	tally_alone(t);
	return code;
}

/* Passes of the loop for about ms milliseconds, or until the run ends. */
static void pump_for(uint32_t ms)
{
	const uint64_t start = sys_monotonic_ns();
	while ((sys_monotonic_ns() - start) / UINT64_C(1000000) < (uint64_t)ms)
	{
		if (!pf_pump(10))
		{
			return;
		}
	}
}

typedef bool dui_ready_fn(dui_app* a, const void* ctx);

/* Passes of the loop until ready answers yes, the patience runs out or the run ends: whether it answered yes. */
static bool pump_until(dui_ready_fn* ready, const void* ctx)
{
	dui_app* a = dui_app_get();
	const uint64_t start = sys_monotonic_ns();
	while (!ready(a, ctx))
	{
		if ((sys_monotonic_ns() - start) / UINT64_C(1000000) >= (uint64_t)PATIENCE_MS || !pf_pump(10))
		{
			return ready(a, ctx);
		}
	}
	return true;
}

static bool frames_reached(dui_app* a, const void* ctx)
{
	return a->frames >= *(const uint64_t*)ctx;
}

/* frames more frames of the machine. */
static bool run_frames(uint64_t frames)
{
	const uint64_t until = dui_app_get()->frames + frames;
	return pump_until(frames_reached, &until);
}

static bool holds(dd_string text, const char* words)
{
	const size_t length = strlen(words);
	size_t i;
	if (length == 0)
	{
		return true;
	}
	for (i = 0; i + length <= text.len; ++i)
	{
		if (memcmp(text.p + i, words, length) == 0)
		{
			return true;
		}
	}
	return false;
}

static bool screen_shows(dui_app* a, const void* ctx)
{
	return holds(dui_screen_text(a), (const char*)ctx);
}

/* The text screen, copied into out, NUL-terminated and cut to fit. */
static void copy_screen(dui_app* a, dd_slice_u8 out)
{
	const dd_string screen = dui_screen_text(a);
	const size_t length = screen.len < out.len ? screen.len : out.len - 1;
	if (length != 0)
	{
		memcpy(out.p, screen.p, length);
	}
	out.p[length] = 0;
}

static uint8_t folded(uint8_t c)
{
	if (c == '\\')
	{
		return '/';
	}
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

/* Whether two host paths are one, ignoring the case of letters and which separator each uses. */
static bool same_path(dd_string a, dd_string b)
{
	size_t i;
	if (a.len != b.len)
	{
		return false;
	}
	for (i = 0; i < a.len; ++i)
	{
		if (folded(a.p[i]) != folded(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

/* ---- Input, as a person gives it ---------------------------------------------------------------------------------- */

static void give(const pf_input* in)
{
	(void)pf_window_input(DUI_WINDOW, in, NULL);
}

static void key(uint16_t code, bool down, uint16_t mods)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint8_t)(down ? PF_IN_KEY_DOWN : PF_IN_KEY_UP);
	in.key = code;
	in.mods = mods;
	give(&in);
}

static void focus(bool gained)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint8_t)PF_IN_FOCUS;
	in.button = (uint8_t)(gained ? 1 : 0);
	give(&in);
}

static void button(bool down, ld_point at, pf_button which)
{
	pf_input in;
	memset(&in, 0, sizeof in);
	in.kind = (uint8_t)(down ? PF_IN_POINTER_DOWN : PF_IN_POINTER_UP);
	in.button = (uint8_t)which;
	in.clicks = 1;
	in.at = at;
	give(&in);
}

/* The point a fraction across and down the screen's canvas, in the window's client pixels. */
static ld_point on_screen(const dui_app* a, float across, float down)
{
	const ld_rectf view = a->screen.view.bounds;
	const ld_rectf canvas = a->screen.screen.control.bounds;
	const float scale = a->screen.view.scale > 0.0f ? a->screen.view.scale : 1.0f;
	ld_point at;
	at.x = (int32_t)((view.x + canvas.x + canvas.width * across) * scale);
	at.y = (int32_t)((view.y + canvas.y + canvas.height * down) * scale);
	return at;
}

/* ---- The picture in the window's frame ---------------------------------------------------------------------------- */

static bool close_to(uint8_t shown, uint32_t wanted)
{
	const int32_t difference = (int32_t)shown - (int32_t)(wanted & 0xFFu);
	return difference >= -8 && difference <= 8;
}

/* Whether the frame shows the picture's pixel (x, y) within a pixel of where the layout puts it, origin being the
   picture's top-left corner in the frame. */
static bool shown_at(const dui_app* a, const dd_image_slice* frame, ld_point origin, int32_t x, int32_t y)
{
	const uint32_t wanted = dui_picture(a)[(size_t)y * (size_t)a->picture_width + (size_t)x];
	const int32_t cx = origin.x + x * a->layout.scale_x;
	const int32_t cy = origin.y + y * a->layout.scale_y;
	int32_t dy;
	int32_t dx;
	for (dy = -1; dy <= 1; ++dy)
	{
		for (dx = -1; dx <= 1; ++dx)
		{
			const int32_t px = cx + dx;
			const int32_t py = cy + dy;
			const uint8_t* p;
			if (px < 0 || py < 0 || px >= frame->width || py >= frame->height)
			{
				continue;
			}
			p = frame->pixels + (size_t)py * (size_t)frame->stride + (size_t)px * 4u;
			if (close_to(p[0], wanted) && close_to(p[1], wanted >> 8) && close_to(p[2], wanted >> 16))
			{
				return true;
			}
		}
	}
	return false;
}

static bool black_at(const dd_image_slice* frame, ld_point at)
{
	const uint8_t* p;
	if (at.x < 0 || at.y < 0 || at.x >= frame->width || at.y >= frame->height)
	{
		return false;
	}
	p = frame->pixels + (size_t)at.y * (size_t)frame->stride + (size_t)at.x * 4u;
	return p[0] == 0 && p[1] == 0 && p[2] == 0;
}

/* The window's last frame shows the picture where the layout puts it - lit pixels of it, spread through it - on black. */
static void check_frame(dd_test* t, const dui_app* a)
{
	pf_window_info info;
	dd_image_slice frame;
	ld_point origin;
	size_t bytes;
	size_t count;
	size_t lit = 0;
	size_t checked = 0;
	size_t i;
	uint8_t* pixels;
	if (!DD_EXPECT_OK(t, pf_window_get(DUI_WINDOW, &info)) ||
	    !DD_EXPECT(t, info.size.width > 0 && info.size.height > 0))
	{
		return;
	}
	bytes = (size_t)info.size.width * (size_t)info.size.height * 4u;
	pixels = (uint8_t*)dd_alloc(t->alloc, bytes);
	if (!DD_EXPECT(t, pixels != NULL))
	{
		return;
	}
	memset(&frame, 0, sizeof frame);
	frame.pixels = pixels;
	frame.stride = (ptrdiff_t)info.size.width * 4;
	frame.width = info.size.width;
	frame.height = info.size.height;
	frame.format = DD_PIXEL_BGRA8;
	if (DD_EXPECT_OK(t, pf_window_screenshot(DUI_WINDOW, frame)))
	{
		const uint32_t* picture = dui_picture(a);
		size_t spacing;
		size_t seen = 0;
		origin = on_screen(a, 0.0f, 0.0f);
		origin.x += a->layout.x;
		origin.y += a->layout.y;
		count = (size_t)a->picture_width * (size_t)a->picture_height;
		for (i = 0; i < count; ++i)
		{
			lit += (picture[i] & 0xFFFFFFu) != 0 ? 1u : 0u;
		}
		/* Every so many lit pixels, so that the samples are spread over what the prompt shows. */
		spacing = lit / (size_t)SAMPLES + 1u;
		for (i = 0; i < count && checked < (size_t)SAMPLES; ++i)
		{
			if ((picture[i] & 0xFFFFFFu) == 0)
			{
				continue;
			}
			seen += 1;
			if (seen % spacing == 0)
			{
				const int32_t x = (int32_t)(i % (size_t)a->picture_width);
				const int32_t y = (int32_t)(i / (size_t)a->picture_width);
				DD_EXPECT(t, shown_at(a, &frame, origin, x, y));
				checked += 1;
			}
		}
		DD_EXPECT(t, checked > 0);
		/* The screen is black round a picture smaller than it. */
		if (a->layout.x > 4)
		{
			ld_point beside = origin;
			beside.x -= a->layout.x / 2;
			beside.y += 4;
			DD_EXPECT(t, black_at(&frame, beside));
		}
		if (a->layout.y > 4)
		{
			ld_point above = origin;
			above.x += 4;
			above.y -= a->layout.y / 2;
			DD_EXPECT(t, black_at(&frame, above));
		}
	}
	dd_free(t->alloc, pixels, bytes);
}

/* ---- The cases ---------------------------------------------------------------------------------------------------- */

/* The layout of a mode on a screen: whole scales, a pixel at least square and at most twice as tall, centred, and
   cropped to its middle where the screen is smaller. */
static void test_layout(dd_test* t)
{
	dui_layout l = dui_layout_for(1280, 780, 720, 400);
	DD_EXPECT_EQ_I64(t, 1, l.scale_x);
	DD_EXPECT_EQ_I64(t, 1, l.scale_y);
	DD_EXPECT_EQ_I64(t, 280, l.x);
	DD_EXPECT_EQ_I64(t, 190, l.y);
	/* 80x25 text, 8x8 cells, under a menu bar. */
	l = dui_layout_for(1280, 772, 640, 200);
	DD_EXPECT_EQ_I64(t, 2, l.scale_x);
	DD_EXPECT_EQ_I64(t, 3, l.scale_y);
	DD_EXPECT_EQ_I64(t, 0, l.x);
	DD_EXPECT_EQ_I64(t, 86, l.y);
	l = dui_layout_for(1280, 800, 320, 200);
	DD_EXPECT_EQ_I64(t, 4, l.scale_x);
	DD_EXPECT_EQ_I64(t, 4, l.scale_y);
	DD_EXPECT_EQ_I64(t, 0, l.x);
	DD_EXPECT_EQ_I64(t, 0, l.y);
	l = dui_layout_for(1280, 800, 640, 200);
	DD_EXPECT_EQ_I64(t, 2, l.scale_x);
	DD_EXPECT_EQ_I64(t, 4, l.scale_y);
	l = dui_layout_for(1280, 300, 320, 200);
	DD_EXPECT_EQ_I64(t, 1, l.scale_x);
	DD_EXPECT_EQ_I64(t, 1, l.scale_y);
	DD_EXPECT_EQ_I64(t, 480, l.x);
	l = dui_layout_for(1920, 1000, 320, 200);
	DD_EXPECT_EQ_I64(t, 5, l.scale_x);
	DD_EXPECT_EQ_I64(t, 5, l.scale_y);
	l = dui_layout_for(320, 240, 640, 480);
	DD_EXPECT_EQ_I64(t, 1, l.scale_x);
	DD_EXPECT_EQ_I64(t, -160, l.x);
	DD_EXPECT_EQ_I64(t, -120, l.y);
	l = dui_layout_for(0, 0, 720, 400);
	DD_EXPECT_EQ_I64(t, 1, l.scale_x);
	DD_EXPECT_EQ_I64(t, 0, l.x);
	DD_EXPECT_EQ_I64(t, 720, l.width);
}

/* The window's keys as the machine's, and the keys characters are typed with. */
static void test_keys(dd_test* t)
{
	dos_machine_key k = DOS_KEY_NONE;
	bool shift = true;
	DD_EXPECT(t, dui_key_of('A') == DOS_KEY_A);
	DD_EXPECT(t, dui_key_of('Z') == DOS_KEY_Z);
	DD_EXPECT(t, dui_key_of('1') == DOS_KEY_NUM1);
	DD_EXPECT(t, dui_key_of('0') == DOS_KEY_NUM0);
	DD_EXPECT(t, dui_key_of((uint16_t)(UI_KEY_F1 + 9)) == DOS_KEY_F10);
	DD_EXPECT(t, dui_key_of(UI_KEY_ENTER) == DOS_KEY_ENTER);
	DD_EXPECT(t, dui_key_of(UI_KEY_TAB) == DOS_KEY_TAB);
	DD_EXPECT(t, dui_key_of(UI_KEY_CONTROL) == DOS_KEY_LEFT_CTRL);
	DD_EXPECT(t, dui_key_of(UI_KEY_ALT) == DOS_KEY_LEFT_ALT);
	DD_EXPECT(t, dui_key_of(UI_KEY_NUMPAD_0) == DOS_KEY_KEYPAD0);
	DD_EXPECT(t, dui_key_of(UI_KEY_APPS) == DOS_KEY_NONE);
	DD_EXPECT(t, dui_key_is_modifier(DOS_KEY_LEFT_SHIFT));
	DD_EXPECT(t, !dui_key_is_modifier(DOS_KEY_A));
	DD_EXPECT(t, dui_character_key('a', &k, &shift) && k == DOS_KEY_A && !shift);
	DD_EXPECT(t, dui_character_key('A', &k, &shift) && k == DOS_KEY_A && shift);
	DD_EXPECT(t, dui_character_key('!', &k, &shift) && k == DOS_KEY_NUM1 && shift);
	DD_EXPECT(t, dui_character_key('\\', &k, &shift) && k == DOS_KEY_BACKSLASH && !shift);
	DD_EXPECT(t, dui_character_key('\n', &k, &shift) && k == DOS_KEY_ENTER);
	DD_EXPECT(t, dui_character_key('\b', &k, &shift) && k == DOS_KEY_BACKSPACE);
	DD_EXPECT(t, !dui_character_key(0x263Au, &k, &shift));
}

/* An agent's chord queues its modifiers round its key, a frame for the key's press, the frames it is held and its
   release; a chord the queue has no room for queues nothing. */
static void test_queue(dd_test* t)
{
	dui_app* a = dui_app_get();
	size_t i;
	dui_clear_queues(a);
	DD_EXPECT_EQ_U64(t, 6, dui_chord_entries(true, false, false, 2));
	DD_EXPECT(t, dui_queue_chord(a, DOS_KEY_A, true, false, false, 2));
	if (DD_EXPECT_EQ_U64(t, 6, a->key_count))
	{
		DD_EXPECT(t, a->keys[0].key == DOS_KEY_LEFT_CTRL && a->keys[0].down == 1 && a->keys[0].step == 0);
		DD_EXPECT(t, a->keys[1].key == DOS_KEY_A && a->keys[1].down == 1 && a->keys[1].step == 1);
		DD_EXPECT(t, a->keys[2].key == DOS_KEY_NONE && a->keys[2].step == 1);
		DD_EXPECT(t, a->keys[3].key == DOS_KEY_NONE && a->keys[3].step == 1);
		DD_EXPECT(t, a->keys[4].key == DOS_KEY_A && a->keys[4].down == 0 && a->keys[4].step == 0);
		DD_EXPECT(t, a->keys[5].key == DOS_KEY_LEFT_CTRL && a->keys[5].down == 0 && a->keys[5].step == 1);
	}
	DD_EXPECT(t, !dui_queues_empty(a));
	for (i = 0; dui_key_room(a) >= 2; ++i)
	{
		(void)dui_queue_chord(a, DOS_KEY_B, false, false, false, 0);
	}
	DD_EXPECT(t, i > 0);
	DD_EXPECT(t, dui_key_room(a) < 2 && !dui_queue_chord(a, DOS_KEY_B, false, false, false, 0));
	DD_EXPECT_EQ_U64(t, (uint64_t)DUI_KEY_QUEUE - (uint64_t)dui_key_room(a), a->key_count);
	dui_clear_queues(a);
	DD_EXPECT(t, dui_queues_empty(a));
	DD_EXPECT_EQ_U64(t, (uint64_t)DUI_KEY_QUEUE, dui_key_room(a));
}

/* An agent's call holds its wait record by key. A record whose call never answered - the client cancelled it - is
   taken again five seconds after its wait would have run out, and the earlier call's key then names nothing, so a late
   answer to it cannot read or let go the record another call holds. */
static void test_waits(dd_test* t)
{
	const uint64_t second = UINT64_C(1000000000);
	dui_app* a = dui_app_get();
	dui_wait* first;
	dui_wait* again;
	uintptr_t key;
	size_t i;
	memset(a->waits, 0, sizeof a->waits);
	first = dui_take_wait(a, 0, 1000);
	if (!DD_EXPECT(t, first != NULL))
	{
		return;
	}
	key = dui_wait_key(a, first);
	DD_EXPECT(t, dui_wait_of(a, key) == first);
	for (i = 1; i < (size_t)DUI_WAITS; ++i)
	{
		DD_EXPECT(t, dui_take_wait(a, 0, 1000) != NULL);
	}
	DD_EXPECT(t, dui_take_wait(a, 6 * second, 1000) == NULL);
	again = dui_take_wait(a, 6 * second + 1, 1000);
	if (DD_EXPECT(t, again == first))
	{
		DD_EXPECT(t, dui_wait_of(a, key) == NULL);
		DD_EXPECT(t, dui_wait_of(a, dui_wait_key(a, again)) == again);
		again->used = false;
		DD_EXPECT(t, dui_wait_of(a, dui_wait_key(a, again)) == NULL);
	}
	memset(a->waits, 0, sizeof a->waits);
}

/* The frames run and presented, the layout of the prompt's mode, and the picture where the layout puts it. */
static void test_picture(dd_test* t)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	dos_scratch s;
	dd_string args[2];
	dui_app* a;
	pf_window_info info;
	if (!dos_scratch_make(t, &s))
	{
		return;
	}
	args[0] = dd_string_cstr("dui");
	args[1] = dos_scratch_path(&s, "", dd_slice_u8_make(storage, sizeof storage));
	if (begin(t, dd_view_string_make(args, sizeof args / sizeof args[0])))
	{
		a = dui_app_get();
		DD_EXPECT(t, run_frames(SETTLE_FRAMES));
		DD_EXPECT(t, a->frames >= (uint64_t)SETTLE_FRAMES);
		DD_EXPECT(t, a->offscreen && !a->sound_on && !a->audio_open);
		DD_EXPECT(t, pf_window_get(DUI_WINDOW, &info) == DD_OK && info.frames > 0);
		DD_EXPECT(t, dos_machine_shell_active(a->machine));
		{
			/* A wait for the prompt is met at the prompt, until a reset or a mount ends it: then it never is, though
			   the next session comes to a prompt of its own. A wait taken after is met again. */
			dui_wait* w = dui_take_wait(a, 0, 1000);
			if (DD_EXPECT(t, w != NULL))
			{
				w->prompt = true;
				DD_EXPECT(t, dui_wait_matched(a, w));
				dui_end_waits(a);
				DD_EXPECT(t, !dui_wait_matched(a, w));
				w->used = false;
				dui_wait* next = dui_take_wait(a, 0, 1000);
				if (DD_EXPECT(t, next != NULL))
				{
					next->prompt = true;
					DD_EXPECT(t, dui_wait_matched(a, next));
					next->used = false;
				}
			}
		}
		DD_EXPECT(t, same_path(dos_folder_host_root(a->host), args[1]));
		DD_EXPECT(t, a->layout.width > 0 && a->layout.height > 0);
		DD_EXPECT(t, a->layout.scale_x >= 1 && a->layout.scale_y >= 1);
		DD_EXPECT(t, a->layout.scale_y <= a->layout.scale_x * 2);
		DD_EXPECT(t, a->layout.x >= 0 && a->layout.y >= 0);
		DD_EXPECT(t, a->picture_width == a->layout.width && a->picture_height == a->layout.height);
		DD_EXPECT(t, a->texture.generation != 0);
		/* Paused, the picture holds still - the cursor stops blinking - and the window catches up with it. */
		dui_set_paused(a, true);
		pump_for(250);
		check_frame(t, a);
		dui_set_paused(a, false);
		DD_EXPECT_EQ_I64(t, 0, end(t));
	}
	dos_scratch_remove(&s);
}

/* A key whose release another window took is let go before the next key presses; a frame that changes the picture
   goes into the same texture; the commands' keys run their commands, not the machine's keys; Alt is the machine's, and
   the menu bar does not hear it; the right and middle buttons are the driver's second and third. */
static void test_input(dd_test* t)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	dos_scratch s;
	dd_string args[2];
	draw_texture_ref texture;
	dos_mouse_info mouse;
	dui_app* a;
	if (!dos_scratch_make(t, &s))
	{
		return;
	}
	args[0] = dd_string_cstr("dui");
	args[1] = dos_scratch_path(&s, "", dd_slice_u8_make(storage, sizeof storage));
	if (begin(t, dd_view_string_make(args, sizeof args / sizeof args[0])))
	{
		a = dui_app_get();
		DD_EXPECT(t, run_frames(SETTLE_FRAMES));
		texture = a->texture;

		/* Ctrl+O opens a dialog, which hears Ctrl's release. */
		key(PF_KEY_CONTROL, true, PF_MOD_CTRL);
		DD_EXPECT(t, a->held[DOS_KEY_LEFT_CTRL] == DUI_HELD_BY_KEY);
		focus(false);
		focus(true);
		key('A', true, 0);
		DD_EXPECT(t, a->held[DOS_KEY_LEFT_CTRL] == DUI_HELD_NONE);
		key('A', false, 0);
		DD_EXPECT(t, a->held[DOS_KEY_A] == DUI_HELD_NONE);
		DD_EXPECT(t, pump_until(screen_shows, ">a"));
		DD_EXPECT(t, run_frames(4));
		DD_EXPECT(t, a->texture.generation == texture.generation && a->texture.index == texture.index);

		/* F9 is Machine > Pause's. */
		key((uint16_t)(PF_KEY_F1 + 8), true, 0);
		key((uint16_t)(PF_KEY_F1 + 8), false, 0);
		(void)pf_pump(0);
		DD_EXPECT(t, a->paused);
		DD_EXPECT(t, a->held[DOS_KEY_F9] == DUI_HELD_NONE);
		key((uint16_t)(PF_KEY_F1 + 8), true, 0);
		key((uint16_t)(PF_KEY_F1 + 8), false, 0);
		(void)pf_pump(0);
		DD_EXPECT(t, !a->paused);

		/* Alt reaches the machine. */
		key(PF_KEY_ALT, true, PF_MOD_ALT);
		DD_EXPECT(t, a->held[DOS_KEY_LEFT_ALT] == DUI_HELD_BY_KEY);
		key(PF_KEY_ALT, false, 0);
		DD_EXPECT(t, a->held[DOS_KEY_LEFT_ALT] == DUI_HELD_NONE);
		DD_EXPECT(t, a->menu.bar.keyboard == 0 && a->menu.bar.open == 0);

		/* A program sees a button held until its release arrives. */
		button(true, on_screen(a, 0.5f, 0.5f), PF_BUTTON_RIGHT);
		button(true, on_screen(a, 0.5f, 0.5f), PF_BUTTON_MIDDLE);
		dos_machine_mouse(a->machine, &mouse);
		DD_EXPECT_EQ_U64(t, 6, mouse.buttons);
		button(false, on_screen(a, 0.5f, 0.5f), PF_BUTTON_RIGHT);
		button(false, on_screen(a, 0.5f, 0.5f), PF_BUTTON_MIDDLE);
		dos_machine_mouse(a->machine, &mouse);
		DD_EXPECT_EQ_U64(t, 0, mouse.buttons);
		DD_EXPECT_EQ_I64(t, 0, end(t));
	}
	dos_scratch_remove(&s);
}

static bool write_program(dd_test* t, dd_string path)
{
	/* mov ax,4c00h; int 21h */
	static const uint8_t exit0[] = {0xB8, 0x00, 0x4C, 0xCD, 0x21};
	const sys_open_mode mode = {SYS_ACCESS_WRITE, SYS_CREATE_ALWAYS, SYS_SHARE_ALL, 0, false};
	sys_file file;
	size_t done = 0;
	dd_status status;
	memset(&file, 0, sizeof file);
	if (!DD_EXPECT_OK(t, sys_file_open(path, mode, &file, NULL)))
	{
		return false;
	}
	status = sys_file_write_at(&file, 0, dd_view_u8_make(exit0, sizeof exit0), &done, NULL);
	sys_file_close(&file);
	return DD_EXPECT_OK(t, status) && DD_EXPECT_EQ_U64(t, sizeof exit0, done);
}

/* What test_files compares, kept out of its frame. */
static char dui_drive_before[DOS_SCRATCH_PATH_MAX];
static char dui_screen_before[DUI_SCREEN_SIZE];
static char dui_screen_after[DUI_SCREEN_SIZE];

/* -r mounts one folder as drive C: while it runs a program kept outside it; a file that is not a DOS program, a path
   that is not there and a file for a folder are refused, leaving the machine alone; a folder is mounted; and the
   window's closing ends the run. */
static void test_files(dd_test* t)
{
	uint8_t drive_storage[DOS_SCRATCH_PATH_MAX];
	uint8_t program_storage[DOS_SCRATCH_PATH_MAX];
	uint8_t note_storage[DOS_SCRATCH_PATH_MAX];
	uint8_t missing_storage[DOS_SCRATCH_PATH_MAX];
	uint8_t root_storage[DOS_SCRATCH_PATH_MAX];
	dos_scratch s;
	dd_string args[4];
	dd_string note;
	dd_string missing;
	dd_string root;
	dd_string drive;
	size_t kept;
	dui_app* a;
	bool going = true;
	uint32_t passes;
	if (!dos_scratch_make(t, &s))
	{
		return;
	}
	note = dos_scratch_path(&s, "note.txt", dd_slice_u8_make(note_storage, sizeof note_storage));
	missing = dos_scratch_path(&s, "missing.com", dd_slice_u8_make(missing_storage, sizeof missing_storage));
	root = dos_scratch_path(&s, "", dd_slice_u8_make(root_storage, sizeof root_storage));
	args[0] = dd_string_cstr("dui");
	args[1] = dd_string_cstr("-r");
	args[2] = dos_scratch_path(&s, "drive", dd_slice_u8_make(drive_storage, sizeof drive_storage));
	args[3] = dos_scratch_path(&s, "exit0.com", dd_slice_u8_make(program_storage, sizeof program_storage));
	if (dos_scratch_make_folder(t, &s, "drive") && dos_scratch_write(t, &s, "note.txt", "not a program") &&
	    write_program(t, args[3]) && begin(t, dd_view_string_make(args, sizeof args / sizeof args[0])))
	{
		a = dui_app_get();
		DD_EXPECT(t, pump_until(screen_shows, "exit code 0"));
		DD_EXPECT(t, same_path(dos_folder_host_root(a->host), args[2]));

		/* Refused before the drive is touched: mounting a folder would bring a new prompt up over what runs. */
		drive = dos_folder_host_root(a->host);
		kept = drive.len < sizeof dui_drive_before ? drive.len : sizeof dui_drive_before - 1;
		if (kept != 0)
		{
			memcpy(dui_drive_before, drive.p, kept);
		}
		dui_drive_before[kept] = 0;
		copy_screen(a, dd_slice_of(dui_screen_before, sizeof dui_screen_before));
		DD_EXPECT(t, dui_open_path(a, note, dd_string_make(NULL, 0)) != NULL);
		DD_EXPECT(t, dui_open_path(a, missing, dd_string_make(NULL, 0)) != NULL);
		DD_EXPECT(t, dui_mount(a, note) != NULL);
		DD_EXPECT(t, same_path(dos_folder_host_root(a->host), dd_string_cstr(dui_drive_before)));
		copy_screen(a, dd_slice_of(dui_screen_after, sizeof dui_screen_after));
		DD_EXPECT(t, strcmp(dui_screen_before, dui_screen_after) == 0);

		/* A folder is the drive, at the prompt. */
		DD_EXPECT(t, dui_open_path(a, root, dd_string_make(NULL, 0)) == NULL);
		DD_EXPECT(t, same_path(dos_folder_host_root(a->host), root));
		DD_EXPECT(t, run_frames(30));
		DD_EXPECT(t, dos_machine_shell_active(a->machine) && !dos_machine_program_running(a->machine));

		/* The close box and Alt+F4 end the run through the window's closing. */
		DD_EXPECT_OK(t, pf_window_close(DUI_WINDOW));
		for (passes = 0; passes < 200 && going; ++passes)
		{
			going = pf_pump(10);
		}
		DD_EXPECT(t, !going);
		DD_EXPECT_EQ_I64(t, 0, end(t));
	}
	dos_scratch_remove(&s);
}

/* -test runs its frames, finds its picture on the screen and ends the run with 0. */
static void test_self_check(dd_test* t)
{
	uint8_t storage[DOS_SCRATCH_PATH_MAX];
	dos_scratch s;
	dd_string args[3];
	bool going = true;
	uint64_t start;
	if (!dos_scratch_make(t, &s))
	{
		return;
	}
	args[0] = dd_string_cstr("dui");
	args[1] = dd_string_cstr("-test");
	args[2] = dos_scratch_path(&s, "", dd_slice_u8_make(storage, sizeof storage));
	if (begin(t, dd_view_string_make(args, sizeof args / sizeof args[0])))
	{
		DD_EXPECT(t, dui_app_get()->self_check);
		start = sys_monotonic_ns();
		while (going && (sys_monotonic_ns() - start) / UINT64_C(1000000) < (uint64_t)PATIENCE_MS)
		{
			going = pf_pump(10);
		}
		DD_EXPECT(t, !going);
		DD_EXPECT(t, dui_app_get()->frames >= (uint64_t)DUI_CHECK_FRAMES);
		DD_EXPECT_EQ_I64(t, 0, end(t));
	}
	dos_scratch_remove(&s);
}

static const dd_test_case dui_cases[] = {
	{"layout", test_layout},   {"keys", test_keys},   {"queue", test_queue}, {"waits", test_waits},
	{"picture", test_picture}, {"input", test_input}, {"files", test_files}, {"self_check", test_self_check},
};

const dd_test_suite dui_suite = {"dui", dui_cases, sizeof dui_cases / sizeof dui_cases[0]};
