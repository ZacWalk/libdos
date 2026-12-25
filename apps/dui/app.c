/* libdos by Zac Walker
 *
 * dui, the windowed app: one window of libdesktop's views over a machine whose drive C: is a folder of the host's. The
 * menu bar's view is the top slot - hidden where the system shows the menus in a menu bar of its own - and the screen's
 * fills the rest. The screen is a canvas: it paints the machine's picture, scaled by a whole number on each axis, and
 * the keys, the text an agent types and the pointer it is given are the machine's - every key, Tab, Alt and F10 among
 * them, but for the commands' keys, which run their commands first. The loop's fixed step runs a frame of the machine 60
 * times a second, or, while the sound is on, whenever the audio stream has room for a frame's sound. A menu, a dialog's
 * answer, a drop, the command line and an agent's tools reach the same few functions: mount, open, reset, pause, sound.
 * Nothing here names an operating system. */

#include "dui.h"

#include "libdesktop/sys/console.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/text/utf.h"

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

enum
{
	SLOT_MENU = 1,
	SLOT_SCREEN = 2,
	MENU_BAR = 100,
	MENU_FILE,
	MENU_MACHINE,
	MENU_HELP,
	/* What a file dialog's answer is for, as its post's token. */
	TOKEN_OPEN_PROGRAM = 1,
	TOKEN_OPEN_FOLDER = 2,
	/* The window's client area at first, at scale 1, and the least it may be: any size, a picture too large for it
	   cropped to its middle. */
	WINDOW_WIDTH = 1280,
	WINDOW_HEIGHT = 800
};

static dui_app app;

dui_app* dui_app_get(void)
{
	return &app;
}

/* ---- The tables --------------------------------------------------------------------------------------------------- */

/* The commands, in the order of their ids, which is the order of their state bytes. A held key never runs its command
   again: in a realtime application a toggle would flicker. Opening a file through the system's dialog is a person's
   alone - an agent's session would leave a dialog on the user's desktop, and dos_open does the same without one - and
   Exit ends the session, which an agent ends by closing its input. */
static const ui_command dui_commands[] = {
	{.id = DUI_CMD_OPEN_PROGRAM,
     .text = DD_STR("&Open Program..."),
     .name = DD_STR("file_open_program"),
     .keys = {UI_MOD_CTRL | 'O', UI_MOD_META | 'O'},
     .flags = UI_COMMAND_NO_REPEAT,
     .tier = UI_AGENT_TIER_REFUSED},
	{.id = DUI_CMD_OPEN_FOLDER,
     .text = DD_STR("Open &Folder..."),
     .name = DD_STR("file_open_folder"),
     .flags = UI_COMMAND_NO_REPEAT,
     .tier = UI_AGENT_TIER_REFUSED},
	{.id = DUI_CMD_EXIT,
     .text = DD_STR("E&xit"),
     .name = DD_STR("file_exit"),
     .keys = {UI_MOD_ALT | (UI_KEY_F1 + 3)},
     .flags = UI_COMMAND_NO_REPEAT,
     .tier = UI_AGENT_TIER_REFUSED,
     .role = UI_COMMAND_ROLE_QUIT},
	{.id = DUI_CMD_RESET,
     .text = DD_STR("&Reset"),
     .name = DD_STR("machine_reset"),
     .keys = {UI_MOD_CTRL | 'R', UI_MOD_META | 'R'},
     .flags = UI_COMMAND_NO_REPEAT},
	{.id = DUI_CMD_PAUSE,
     .text = DD_STR("&Pause"),
     .name = DD_STR("machine_pause"),
     .keys = {UI_KEY_F1 + 8},
     .flags = UI_COMMAND_CHECKABLE | UI_COMMAND_NO_REPEAT},
	{.id = DUI_CMD_SOUND,
     .text = DD_STR("&Sound"),
     .name = DD_STR("machine_sound"),
     .flags = UI_COMMAND_CHECKABLE | UI_COMMAND_NO_REPEAT},
	{.id = DUI_CMD_ABOUT,
     .text = DD_STR("&About dui"),
     .name = DD_STR("help_about_dui"),
     .flags = UI_COMMAND_NO_REPEAT,
     .role = UI_COMMAND_ROLE_ABOUT},
};

_Static_assert(sizeof dui_commands / sizeof dui_commands[0] == DUI_COMMAND_COUNT, "a state byte for each command");

static const ui_menu_entry dui_file_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = DUI_CMD_OPEN_PROGRAM},
	{.kind = UI_MENU_COMMAND, .command = DUI_CMD_OPEN_FOLDER},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_COMMAND, .command = DUI_CMD_EXIT},
};

/* What the emulated PC does, and whether its speaker and AdLib are heard. */
static const ui_menu_entry dui_machine_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = DUI_CMD_RESET},
	{.kind = UI_MENU_COMMAND, .command = DUI_CMD_PAUSE},
	{.kind = UI_MENU_SEPARATOR},
	{.kind = UI_MENU_COMMAND, .command = DUI_CMD_SOUND},
};

static const ui_menu_entry dui_help_entries[] = {
	{.kind = UI_MENU_COMMAND, .command = DUI_CMD_ABOUT},
};

static const ui_menu_entry dui_bar_entries[] = {
	{.kind = UI_MENU_SUBMENU, .menu = MENU_FILE},
	{.kind = UI_MENU_SUBMENU, .menu = MENU_MACHINE},
	{.kind = UI_MENU_SUBMENU, .menu = MENU_HELP},
};

static const ui_menu dui_menus[] = {
	{.id = MENU_BAR,
     .text = DD_STR("Menu bar"),
     .entries = dui_bar_entries,
     .entry_count = (uint32_t)(sizeof dui_bar_entries / sizeof dui_bar_entries[0])},
	{.id = MENU_FILE,
     .text = DD_STR("&File"),
     .entries = dui_file_entries,
     .entry_count = (uint32_t)(sizeof dui_file_entries / sizeof dui_file_entries[0])},
	{.id = MENU_MACHINE,
     .text = DD_STR("&Machine"),
     .entries = dui_machine_entries,
     .entry_count = (uint32_t)(sizeof dui_machine_entries / sizeof dui_machine_entries[0])},
	{.id = MENU_HELP,
     .text = DD_STR("&Help"),
     .entries = dui_help_entries,
     .entry_count = (uint32_t)(sizeof dui_help_entries / sizeof dui_help_entries[0])},
};

static const ui_app_def dui_tables = {
	.name = DD_STR("dui"),
	.command_count = DUI_COMMAND_COUNT,
	.commands = dui_commands,
	.command_states = app.command_states,
	.menus = dui_menus,
	.menu_count = (uint32_t)(sizeof dui_menus / sizeof dui_menus[0]),
	.menu_bar = MENU_BAR,
};

/* ---- The views ---------------------------------------------------------------------------------------------------- */

static const ui_slot dui_slots[] = {
	{.slot = SLOT_MENU, .dock = UI_TOP},
	{.slot = SLOT_SCREEN, .dock = UI_FILL},
};

static const ui_def dui_menu_def[] = {
	{.kind = UI_ROW, .children = 1},
	{.kind = UI_MENU_BAR, .id = DUI_ID_MENU_BAR, .grow = 1, .state = offsetof(dui_menu_view, bar), .group = MENU_BAR},
};

/* The canvas takes the keyboard, so every key is its view's, and what is dropped on it. */
static const ui_def dui_screen_def[] = {
	{.kind = UI_COLUMN, .children = 1},
	{.kind = UI_CANVAS,
     .id = DUI_ID_SCREEN,
     .grow = 1,
     .align = UI_ALIGN_STRETCH,
     .state = offsetof(dui_screen_view, screen),
     .text = DD_STR("DOS screen"),
     .flags = UI_FOCUSABLE | UI_DROP},
};

static const ui_def dui_message_def[] = {
	{.kind = UI_COLUMN, .children = 2, .gap = 16},
	{.kind = UI_LABEL,
     .id = DUI_ID_MESSAGE_TEXT,
     .state = offsetof(dui_message_view, text),
     .buffer = offsetof(dui_message_view, text_buf),
     .capacity = sizeof(((dui_message_view*)0)->text_buf),
     .flags = UI_WRAP | UI_SELECTABLE},
	{.kind = UI_BUTTON,
     .id = DUI_ID_MESSAGE_OK,
     .align = UI_ALIGN_END,
     .state = offsetof(dui_message_view, ok),
     .text = DD_STR("OK"),
     .flags = UI_PRIMARY | UI_CANCEL},
};

static const char dui_about[] = "dui\n\nA DOS program emulator built on libdos: 8086/80186, VGA/EGA/CGA, AdLib and PC "
								"speaker, with DOS and BIOS services mapped rather than emulated.\n\n"
								"https://github.com/ZacWalk/libdos";

/* ---- Small things ------------------------------------------------------------------------------------------------- */

static dd_string none(void)
{
	return dd_string_make(NULL, 0);
}

/* A length as printf's precision takes one, and a string's bytes as "%.*s" takes them: never null. */
static int width_of(size_t length)
{
	return length < (size_t)INT_MAX ? (int)length : INT_MAX;
}

static const char* chars_of(dd_string text)
{
	return text.p != NULL ? (const char*)text.p : "";
}

static uint8_t lower(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

/* Whether text is word, ignoring the case of ASCII letters. */
static bool same_letters(dd_string text, const char* word)
{
	const size_t length = strlen(word);
	size_t i;
	if (text.len != length)
	{
		return false;
	}
	for (i = 0; i < length; ++i)
	{
		if (lower(text.p[i]) != lower((uint8_t)word[i]))
		{
			return false;
		}
	}
	return true;
}

static void log_line(const char* text)
{
	sys_log* log = pf_log();
	if (log != NULL)
	{
		sys_log_write(log, SYS_LOG_MESSAGE, dd_string_cstr("dui"), dd_string_cstr(text));
	}
}

/* ---- Paths -------------------------------------------------------------------------------------------------------- */

static bool path_info(dd_string path, sys_file_info* info)
{
	return path.len != 0 && sys_path_info(path, info, NULL) == DD_OK;
}

static bool is_dos_program(dd_string path)
{
	const dd_string extension = sys_path_extension(path);
	return same_letters(extension, ".exe") || same_letters(extension, ".com");
}

/* The process's current folder, in the state's storage; "." where the system cannot say. */
static dd_string current_folder(dui_app* a)
{
	dd_string folder = none();
	if (sys_folder_path(SYS_FOLDER_CURRENT, dd_slice_u8_make((uint8_t*)a->place, sizeof a->place), &folder, NULL) !=
	        DD_OK ||
	    folder.len == 0)
	{
		return dd_string_cstr(".");
	}
	return folder;
}

/* path, NUL-terminated in the state's storage: false where it does not fit. */
static bool keep_path(dui_app* a, dd_string path)
{
	if (path.len == 0 || path.len >= sizeof a->path)
	{
		return false;
	}
	memmove(a->path, path.p, path.len);
	a->path[path.len] = 0;
	return true;
}

static dd_string kept_path(const dui_app* a)
{
	return dd_string_cstr(a->path);
}

/* ---- The picture -------------------------------------------------------------------------------------------------- */

dui_layout dui_layout_for(int32_t screen_width, int32_t screen_height, int32_t width, int32_t height)
{
	dui_layout layout;
	layout.x = 0;
	layout.y = 0;
	layout.scale_x = 1;
	layout.scale_y = 1;
	layout.width = width;
	layout.height = height;
	if (width <= 0 || height <= 0 || screen_width <= 0 || screen_height <= 0)
	{
		return layout;
	}
	layout.scale_x = screen_width / width > 1 ? screen_width / width : 1;
	layout.scale_y = screen_height / height > 1 ? screen_height / height : 1;
	/* A pixel at least square, and at most twice as tall as it is wide: about its shape on the display a 200-line mode
	   was written for. A fractional factor would drop or double single rows, which makes a screen look uneven. */
	while (layout.scale_x > layout.scale_y && layout.scale_x > 1)
	{
		layout.scale_x -= 1;
	}
	if (layout.scale_y > layout.scale_x * 2)
	{
		layout.scale_y = layout.scale_x * 2;
	}
	layout.x = (screen_width - width * layout.scale_x) / 2;
	layout.y = (screen_height - height * layout.scale_y) / 2;
	return layout;
}

const uint32_t* dui_picture(const dui_app* a)
{
	return a->pictures[a->shown & 1u];
}

void dui_show_frame(dui_app* a)
{
	draw_textures* textures = pf_textures();
	dd_image_view picture;
	dd_image_view view;
	uint32_t* next;
	size_t bytes;
	bool same_size;
	if (a->machine == NULL || textures == NULL)
	{
		return;
	}
	picture = dos_machine_picture(a->machine);
	if (picture.pixels == NULL || picture.width <= 0 || picture.height <= 0 ||
	    picture.stride != (ptrdiff_t)picture.width * 4)
	{
		return;
	}
	bytes = (size_t)picture.width * (size_t)picture.height * 4u;
	if (bytes > sizeof a->pictures[0])
	{
		return;
	}
	same_size = picture.width == a->picture_width && picture.height == a->picture_height;
	/* A frame like the last draws nothing: a prompt whose cursor blinks redraws as it blinks, and the window is idle
	   between. */
	if (same_size && a->texture.generation != 0 && memcmp(dui_picture(a), picture.pixels, bytes) == 0)
	{
		return;
	}
	/* The texture holds the frame shown, unchanged, while this one is copied into the other buffer and replaces it. */
	next = a->pictures[(a->shown + 1u) & 1u];
	memcpy(next, picture.pixels, bytes);
	view = picture;
	view.pixels = (const uint8_t*)next;
	if (same_size && a->texture.generation != 0 && draw_textures_replace(textures, a->texture, view) != DD_OK)
	{
		draw_textures_remove(textures, a->texture);
		memset(&a->texture, 0, sizeof a->texture);
	}
	if (!same_size || a->texture.generation == 0)
	{
		if (a->texture.generation != 0)
		{
			draw_textures_remove(textures, a->texture);
		}
		memset(&a->texture, 0, sizeof a->texture);
		if (draw_textures_borrow(textures, view, &a->texture) != DD_OK)
		{
			memset(&a->texture, 0, sizeof a->texture);
			log_line("the screen's texture could not be made");
		}
	}
	a->shown = (a->shown + 1u) & 1u;
	a->picture_width = picture.width;
	a->picture_height = picture.height;
	if (ui_view_shown(&a->screen.view))
	{
		ui_update(&a->screen.view, DUI_ID_SCREEN);
	}
}

/* The picture on black where the layout puts it, point-sampled: every pixel of the machine's a solid block. */
static void paint_screen(dui_app* a, const ui_paint_event* p)
{
	const int32_t width = p->pixels.right - p->pixels.left;
	const int32_t height = p->pixels.bottom - p->pixels.top;
	ld_rect dst;
	ld_rect whole;
	a->painted = p->pixels;
	a->scale = p->scale > 0.0f ? p->scale : 1.0f;
	a->layout = dui_layout_for(width, height, a->picture_width, a->picture_height);
	draw_list_fill_rect(p->rec, p->pixels, draw_color_rgba8(0, 0, 0, 255));
	if (a->texture.generation == 0 || a->picture_width <= 0 || a->picture_height <= 0)
	{
		return;
	}
	dst.left = p->pixels.left + a->layout.x;
	dst.top = p->pixels.top + a->layout.y;
	dst.right = dst.left + a->picture_width * a->layout.scale_x;
	dst.bottom = dst.top + a->picture_height * a->layout.scale_y;
	memset(&whole, 0, sizeof whole);
	draw_list_image(p->rec, a->texture, dst, whole, 0, 1.0f, DRAW_SAMPLER_POINT);
}

dd_string dui_screen_text(dui_app* a)
{
	dos_video_info video;
	size_t length = 0;
	if (a->machine == NULL)
	{
		return none();
	}
	dos_machine_video(a->machine, &video);
	if (!video.text ||
	    dos_machine_text_screen(a->machine, dd_slice_u8_make(a->screen_text, sizeof a->screen_text), &length) != DD_OK)
	{
		return none();
	}
	while (length > 0 && a->screen_text[length - 1] == '\n')
	{
		length -= 1;
	}
	return dd_string_make(a->screen_text, length);
}

/* What the screen shows, for the agent and a screen reader: the text screen, or the graphics mode. */
static uint32_t describe_screen(dui_app* a, ui_reply* reply)
{
	ui_access_node node;
	dos_video_info video;
	char words[96];
	memset(&node, 0, sizeof node);
	node.key = 1;
	node.state = (uint64_t)(UI_STATE_READ_ONLY | UI_STATE_MULTILINE);
	node.name = dd_string_cstr("DOS screen");
	node.role = UI_ROLE_DOCUMENT;
	node.parent = UINT32_MAX;
	if (a->machine != NULL)
	{
		dos_machine_video(a->machine, &video);
		node.value = dui_screen_text(a);
		if (!video.text)
		{
			const int made = snprintf(words, sizeof words, "graphics mode %02" PRIX32 "h, %" PRId32 "x%" PRId32,
			                          (uint32_t)video.mode, video.width, video.height);
			node.value = made > 0 ? dd_string_cstr(words) : none();
		}
	}
	if (a->scale > 0.0f)
	{
		node.bounds.x = (float)a->layout.x / a->scale;
		node.bounds.y = (float)a->layout.y / a->scale;
		node.bounds.width = (float)(a->picture_width * a->layout.scale_x) / a->scale;
		node.bounds.height = (float)(a->picture_height * a->layout.scale_y) / a->scale;
	}
	/* A screen longer than the reply's room is cut, and still described. */
	(void)ui_reply_node(reply, &node);
	return UI_ANSWERED;
}

/* ---- The title ---------------------------------------------------------------------------------------------------- */

dd_string dui_running(const dos_machine* m)
{
	const dd_string name = dos_machine_program_name(m);
	if (name.len != 0)
	{
		return name;
	}
	return dd_string_cstr(dos_machine_shell_active(m) ? "command prompt" : "no program");
}

void dui_update_title(dui_app* a)
{
	char title[DUI_TITLE_TEXT];
	dos_video_info video;
	dd_string name;
	int made;
	if (a->machine == NULL)
	{
		return;
	}
	dos_machine_video(a->machine, &video);
	name = dui_running(a->machine);
	made = snprintf(title, sizeof title, "dui - %.*s - mode %02" PRIX32 "h %" PRId32 "x%" PRId32 "%s",
	                width_of(name.len), chars_of(name), (uint32_t)video.mode, video.width, video.height,
	                a->paused ? " - paused" : "");
	if (made <= 0 || strcmp(title, a->title) == 0)
	{
		return;
	}
	memcpy(a->title, title, sizeof a->title);
	/* A window that is not open yet, or has gone, has no caption to say it in. */
	(void)pf_window_set_title(DUI_WINDOW, dd_string_cstr(a->title));
}

/* ---- The sound ---------------------------------------------------------------------------------------------------- */

/* The frames keep the device's time from now: a step a few times a frame runs one whenever the stream has room for its
   sound, so the stream neither runs dry nor overflows as the wall clock drifts from the device's. */
static void start_audio(dui_app* a)
{
	if (a->audio_open || a->machine == NULL)
	{
		return;
	}
	if (pf_audio_stream_open(DOS_SAMPLE_RATE, 1, DUI_AUDIO_BLOCKS, a->alloc, &a->audio) != DD_OK)
	{
		memset(&a->audio, 0, sizeof a->audio);
		return;
	}
	a->audio_open = true;
	dos_machine_set_audio_enabled(a->machine, true);
	/* A rate the run cannot take leaves it where it was. */
	(void)pf_step_rate((double)DUI_PACED_STEPS);
}

/* The wall clock paces the frames again. */
static void stop_audio(dui_app* a)
{
	if (a->audio_open)
	{
		pf_audio_stream_stop(&a->audio);
		pf_audio_stream_close(&a->audio);
		a->audio_open = false;
		(void)pf_step_rate((double)DUI_FRAMES_PER_SECOND);
	}
	if (a->machine != NULL)
	{
		dos_machine_set_audio_enabled(a->machine, false);
	}
}

/* One frame's sound to the stream. A stream that refuses a frame it had room for is let go of, and the machine runs on
   by the wall clock, silent. */
static void submit_audio(dui_app* a)
{
	dd_slice_i16 samples;
	if (!a->audio_open || a->machine == NULL || !pf_audio_stream_can_write(&a->audio))
	{
		return;
	}
	samples.p = a->samples;
	samples.len = DUI_SAMPLES_PER_FRAME;
	dos_machine_generate_audio(a->machine, samples);
	if (!pf_audio_stream_write(&a->audio, dd_view_of(a->samples, sizeof a->samples)))
	{
		stop_audio(a);
	}
}

static void commands_changed(dui_app* a)
{
	ui_window* w = pf_window_ui(DUI_WINDOW);
	a->command_states[DUI_CMD_PAUSE - 1] = (uint8_t)(a->paused ? UI_COMMAND_CHECKED : 0);
	a->command_states[DUI_CMD_SOUND - 1] = (uint8_t)(a->sound_on ? UI_COMMAND_CHECKED : 0);
	if (w != NULL)
	{
		ui_commands_changed(w);
	}
}

void dui_set_sound(dui_app* a, bool on)
{
	a->sound_on = on;
	if (on)
	{
		start_audio(a);
	}
	else
	{
		stop_audio(a);
	}
	commands_changed(a);
}

void dui_set_paused(dui_app* a, bool paused)
{
	a->paused = paused;
	commands_changed(a);
	dui_update_title(a);
}

/* A machine that goes to sleep with the computer stops its sound, and starts it again when it wakes. */
static void system_heard(void* ctx, pf_system_event event)
{
	dui_app* a = (dui_app*)ctx;
	if (event == PF_SYS_SUSPENDING)
	{
		stop_audio(a);
	}
	else if (event == PF_SYS_RESUMED && a->sound_on)
	{
		start_audio(a);
	}
}

/* ---- The keyboard ------------------------------------------------------------------------------------------------- */

static void hold(dui_app* a, dos_machine_key key, uint8_t by, uint16_t vk)
{
	dos_machine_key_down(a->machine, key);
	a->held[(size_t)key] = by;
	a->key_vk[(size_t)key] = vk;
}

static void let_go(dui_app* a, dos_machine_key key)
{
	if (a->held[(size_t)key] == DUI_HELD_NONE)
	{
		return;
	}
	dos_machine_key_up(a->machine, key);
	a->held[(size_t)key] = DUI_HELD_NONE;
	a->key_vk[(size_t)key] = 0;
}

/* What the window no longer holds, the machine lets go of: a key released while another window had the keyboard - a
   dialog, a menu, another application - would otherwise stay down in the machine, and turn every later key into
   Ctrl+key. */
static void let_go_lost_keys(dui_app* a)
{
	size_t i;
	for (i = 1; i < (size_t)DOS_MACHINE_KEY_COUNT; ++i)
	{
		if (a->held[i] == DUI_HELD_BY_KEY && !pf_key_down(a->key_vk[i]))
		{
			let_go(a, (dos_machine_key)i);
		}
	}
}

static bool push_key(dui_app* a, dos_machine_key key, bool down, bool step)
{
	dui_queued_key* item;
	if (a->key_count >= (size_t)DUI_KEY_QUEUE)
	{
		return false;
	}
	item = &a->keys[(a->key_head + a->key_count) % (size_t)DUI_KEY_QUEUE];
	item->key = (uint8_t)key;
	item->down = (uint8_t)(down ? 1 : 0);
	item->step = (uint8_t)(step ? 1 : 0);
	item->reserved = 0;
	a->key_count += 1;
	return true;
}

size_t dui_key_room(const dui_app* a)
{
	return (size_t)DUI_KEY_QUEUE - a->key_count;
}

bool dui_queues_empty(const dui_app* a)
{
	return a->key_count == 0 && a->mouse_count == 0;
}

size_t dui_chord_entries(bool ctrl, bool shift, bool alt, uint32_t hold_frames)
{
	return 2u + (ctrl ? 2u : 0u) + (shift ? 2u : 0u) + (alt ? 2u : 0u) + (size_t)hold_frames;
}

bool dui_queue_chord(dui_app* a, dos_machine_key key, bool ctrl, bool shift, bool alt, uint32_t hold_frames)
{
	uint32_t i;
	if (dui_key_room(a) < dui_chord_entries(ctrl, shift, alt, hold_frames) || key == DOS_KEY_NONE)
	{
		return false;
	}
	if (ctrl)
	{
		(void)push_key(a, DOS_KEY_LEFT_CTRL, true, false);
	}
	if (shift)
	{
		(void)push_key(a, DOS_KEY_LEFT_SHIFT, true, false);
	}
	if (alt)
	{
		(void)push_key(a, DOS_KEY_LEFT_ALT, true, false);
	}
	(void)push_key(a, key, true, true);
	/* A frame each with nothing pressed or let go: the key stays down through them. */
	for (i = 0; i < hold_frames; ++i)
	{
		(void)push_key(a, DOS_KEY_NONE, false, true);
	}
	(void)push_key(a, key, false, !(alt || shift || ctrl));
	if (alt)
	{
		(void)push_key(a, DOS_KEY_LEFT_ALT, false, !(shift || ctrl));
	}
	if (shift)
	{
		(void)push_key(a, DOS_KEY_LEFT_SHIFT, false, !ctrl);
	}
	if (ctrl)
	{
		(void)push_key(a, DOS_KEY_LEFT_CTRL, false, true);
	}
	return true;
}

bool dui_queue_mouse(dui_app* a, dui_queued_mouse event)
{
	if (a->mouse_count >= (size_t)DUI_MOUSE_QUEUE)
	{
		return false;
	}
	a->mice[(a->mouse_head + a->mouse_count) % (size_t)DUI_MOUSE_QUEUE] = event;
	a->mouse_count += 1;
	return true;
}

void dui_clear_queues(dui_app* a)
{
	size_t i;
	a->key_head = 0;
	a->key_count = 0;
	a->mouse_head = 0;
	a->mouse_count = 0;
	a->agent_mods = 0;
	if (a->machine == NULL)
	{
		memset(a->held, 0, sizeof a->held);
		memset(a->key_vk, 0, sizeof a->key_vk);
		return;
	}
	for (i = 1; i < (size_t)DOS_MACHINE_KEY_COUNT; ++i)
	{
		let_go(a, (dos_machine_key)i);
	}
}

/* The queued keys up to the end of a frame's, and the mouse events due. */
static void pump_queues(dui_app* a)
{
	while (a->key_count != 0)
	{
		const dui_queued_key item = a->keys[a->key_head];
		a->key_head = (a->key_head + 1u) % (size_t)DUI_KEY_QUEUE;
		a->key_count -= 1;
		if (item.key != (uint8_t)DOS_KEY_NONE && item.key < (uint8_t)DOS_MACHINE_KEY_COUNT)
		{
			if (item.down != 0)
			{
				hold(a, (dos_machine_key)item.key, DUI_HELD_BY_AGENT, 0);
			}
			else
			{
				let_go(a, (dos_machine_key)item.key);
			}
		}
		if (item.step != 0)
		{
			break;
		}
	}
	while (a->mouse_count != 0)
	{
		dui_queued_mouse* item = &a->mice[a->mouse_head];
		if (item->frames_wait > 0)
		{
			item->frames_wait = (uint8_t)(item->frames_wait - 1u);
			break;
		}
		if (item->moves != 0)
		{
			dos_machine_mouse_move(a->machine, item->x, item->y);
		}
		if (item->button != (uint8_t)DUI_BUTTON_NONE)
		{
			dos_machine_mouse_button(a->machine, item->button, item->down != 0);
		}
		a->mouse_head = (a->mouse_head + 1u) % (size_t)DUI_MOUSE_QUEUE;
		a->mouse_count -= 1;
	}
}

/* An agent's key, through the queue, so its keys keep their order with what it types and reach the machine a frame
   apart. The modifiers its chord names are pressed round it, since a session presses a chord as one key. */
static void queue_agent_key(dui_app* a, dos_machine_key key, uint16_t mods, bool down)
{
	const uint8_t ctrl = (uint8_t)(UI_MOD_CTRL >> 8);
	const uint8_t shift = (uint8_t)(UI_MOD_SHIFT >> 8);
	const uint8_t alt = (uint8_t)(UI_MOD_ALT >> 8);
	uint8_t pressed = 0;
	if (dui_key_is_modifier(key))
	{
		(void)push_key(a, key, down, !down);
		return;
	}
	if (dui_key_room(a) < 8u)
	{
		return;
	}
	if (down)
	{
		if ((mods & UI_MOD_CTRL) != 0)
		{
			(void)push_key(a, DOS_KEY_LEFT_CTRL, true, false);
			pressed = (uint8_t)(pressed | ctrl);
		}
		if ((mods & UI_MOD_SHIFT) != 0)
		{
			(void)push_key(a, DOS_KEY_LEFT_SHIFT, true, false);
			pressed = (uint8_t)(pressed | shift);
		}
		if ((mods & UI_MOD_ALT) != 0)
		{
			(void)push_key(a, DOS_KEY_LEFT_ALT, true, false);
			pressed = (uint8_t)(pressed | alt);
		}
		(void)push_key(a, key, true, true);
		a->agent_mods = pressed;
		return;
	}
	pressed = a->agent_mods;
	a->agent_mods = 0;
	(void)push_key(a, key, false, pressed == 0);
	if ((pressed & alt) != 0)
	{
		(void)push_key(a, DOS_KEY_LEFT_ALT, false, (pressed & (shift | ctrl)) == 0);
	}
	if ((pressed & shift) != 0)
	{
		(void)push_key(a, DOS_KEY_LEFT_SHIFT, false, (pressed & ctrl) == 0);
	}
	if ((pressed & ctrl) != 0)
	{
		(void)push_key(a, DOS_KEY_LEFT_CTRL, false, true);
	}
}

/* A command's key runs it before the machine sees it, as a menu's accelerator does; a held one runs nothing again. An
   agent's runs only what its tiers grant, which the window holds it to. True where the key is a command's. */
static bool command_key(dui_app* a, const ui_input* in, uint16_t via)
{
	const uint16_t chord = (uint16_t)((in->mods & UI_MOD_MASK) | (in->key & UI_KEY_MASK));
	size_t i;
	size_t k;
	for (i = 0; i < (size_t)DUI_COMMAND_COUNT; ++i)
	{
		for (k = 0; k < (size_t)UI_COMMAND_KEYS && dui_commands[i].keys[k] != 0; ++k)
		{
			ui_window* w;
			if (dui_commands[i].keys[k] != chord)
			{
				continue;
			}
			w = pf_window_ui(DUI_WINDOW);
			if ((in->mods & UI_MOD_REPEAT) == 0 && w != NULL &&
			    (a->command_states[i] & (UI_COMMAND_DISABLED | UI_COMMAND_HIDDEN)) == 0)
			{
				/* An agent's command its tiers do not grant is refused, and the window keeps that for the agent to
				   report; the command itself is heard after this callback returns. */
				(void)ui_command_run(w, dui_commands[i].id, 0, via);
			}
			return true;
		}
	}
	return false;
}

/* The menu key, which the machine's keyboard has not got, opens the menus where the screen keeps Alt and F10. */
static void open_menus(dui_app* a)
{
	ld_pointf at;
	at.x = 8.0f;
	at.y = 8.0f;
	/* A window whose popups are all open has no room for another: nothing opens. */
	(void)ui_menu_show(&a->screen.view, MENU_BAR, DUI_ID_SCREEN, 0, at);
}

static uint32_t key_heard(dui_app* a, const ui_event* e)
{
	const ui_input* in = &e->in.input;
	const bool down = in->kind == (uint16_t)UI_IN_KEY_DOWN;
	const uint16_t code = (uint16_t)(in->key & UI_KEY_MASK);
	dos_machine_key key;
	if (in->kind != (uint16_t)UI_IN_KEY_DOWN && in->kind != (uint16_t)UI_IN_KEY_UP)
	{
		return UI_DEFAULT;
	}
	if (down && command_key(a, in, e->via))
	{
		return UI_DONE;
	}
	if (down && code == (uint16_t)UI_KEY_APPS && (in->mods & UI_MOD_MASK) == 0)
	{
		open_menus(a);
		return UI_DONE;
	}
	key = dui_key_of(code);
	if (key == DOS_KEY_NONE || a->machine == NULL)
	{
		return UI_DEFAULT;
	}
	if (e->via == (uint16_t)UI_VIA_AGENT)
	{
		queue_agent_key(a, key, in->mods, down);
	}
	else if (down)
	{
		/* What another window took the release of is let go before this key presses: the key types itself, not
		   Ctrl+key. */
		let_go_lost_keys(a);
		hold(a, key, DUI_HELD_BY_KEY, code);
	}
	else
	{
		let_go(a, key);
	}
	return UI_DONE;
}

/* Text typed into the screen. A person's typing has reached the machine as its keys already; an agent's, or a screen
   reader's, is typed through the queue, a character a chord. */
static uint32_t text_heard(dui_app* a, const ui_event* e)
{
	size_t at = 0;
	if (e->via == (uint16_t)UI_VIA_KEY || a->machine == NULL)
	{
		return UI_DONE;
	}
	while (at < e->in.text.len)
	{
		const uint32_t c = txt_utf8_pop(e->in.text, &at);
		dos_machine_key key = DOS_KEY_NONE;
		bool shift = false;
		if (dui_character_key(c, &key, &shift))
		{
			/* What the queue has no room for is not typed. */
			(void)dui_queue_chord(a, key, false, shift, false, 0);
		}
	}
	return UI_DONE;
}

/* ---- The mouse ---------------------------------------------------------------------------------------------------- */

/* The driver's buttons are the left, the right and the middle, in that order; the side buttons are none of them. */
static dui_button driver_button(uint16_t button)
{
	switch (button)
	{
	case UI_POINTER_LEFT: return DUI_BUTTON_LEFT;
	case UI_POINTER_RIGHT: return DUI_BUTTON_RIGHT;
	case UI_POINTER_MIDDLE: return DUI_BUTTON_MIDDLE;
	default: return DUI_BUTTON_NONE;
	}
}

/* A point of the screen, in its dips, as a pixel of the picture - through the same layout the picture is drawn with,
   so the pointer lands where the user sees it - held to the picture; whether it is on the screen at all. */
static bool screen_point(const dui_app* a, ld_pointf at, int32_t* x, int32_t* y)
{
	const float scale = a->scale > 0.0f ? a->scale : 1.0f;
	const int32_t px = (int32_t)floorf(at.x * scale);
	const int32_t py = (int32_t)floorf(at.y * scale);
	const dui_layout* l = &a->layout;
	const int32_t sx = l->scale_x > 1 ? l->scale_x : 1;
	const int32_t sy = l->scale_y > 1 ? l->scale_y : 1;
	const int32_t last_x = l->width > 1 ? l->width - 1 : 0;
	const int32_t last_y = l->height > 1 ? l->height - 1 : 0;
	int32_t dx = (px - l->x) / sx;
	int32_t dy = (py - l->y) / sy;
	dx = dx < 0 ? 0 : (dx > last_x ? last_x : dx);
	dy = dy < 0 ? 0 : (dy > last_y ? last_y : dy);
	*x = dx;
	*y = dy;
	return px >= 0 && py >= 0 && px < a->painted.right - a->painted.left && py < a->painted.bottom - a->painted.top;
}

/* The pointer over the screen is the machine's alone. A press counts where it lands on the screen, a release
   wherever it is let go. */
static uint32_t pointer_heard(dui_app* a, const ui_event* e)
{
	const ui_input* in = &e->in.input;
	int32_t x = 0;
	int32_t y = 0;
	dui_button button;
	bool inside;
	if (a->machine == NULL || a->picture_width <= 0)
	{
		return UI_DONE;
	}
	inside = screen_point(a, in->at, &x, &y);
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE: dos_machine_mouse_move(a->machine, x, y); return UI_DONE;
	case UI_IN_POINTER_DOWN:
		button = driver_button(in->button);
		if (button != DUI_BUTTON_NONE && inside)
		{
			dos_machine_mouse_button(a->machine, (uint32_t)button, true);
		}
		return UI_DONE;
	case UI_IN_POINTER_UP:
		button = driver_button(in->button);
		if (button != DUI_BUTTON_NONE)
		{
			dos_machine_mouse_button(a->machine, (uint32_t)button, false);
		}
		return UI_DONE;
	case UI_IN_CAPTURE_LOST:
		/* The system took the pointer from a press, whose release will not come: the program sees every button let
		   go. */
		for (uint32_t each = (uint32_t)DUI_BUTTON_LEFT; each < (uint32_t)DUI_BUTTON_NONE; ++each)
		{
			dos_machine_mouse_button(a->machine, each, false);
		}
		return UI_DONE;
	default: return UI_DEFAULT;
	}
}

/* ---- Messages ----------------------------------------------------------------------------------------------------- */

static uint32_t message_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)ctx;
	(void)reply;
	switch (e->type)
	{
	case UI_EV_PRESS:
		if (e->id == DUI_ID_MESSAGE_OK)
		{
			ui_view_close(view);
			return UI_DONE;
		}
		return UI_DEFAULT;
	case UI_EV_LINK:
		/* About's address opens in a person's browser; an agent's press opens nothing on the user's desktop. A browser
		   that will not start has nothing to show. */
		if (e->via != (uint16_t)UI_VIA_AGENT)
		{
			(void)sys_open_url(e->in.text, NULL);
		}
		return UI_DONE;
	default: return UI_DEFAULT;
	}
}

/* The message dialog over the window, or its words changed where it shows already. */
static void show_message(dui_app* a, const char* title, const char* text)
{
	ui_window* w = pf_window_ui(DUI_WINDOW);
	ui_dialog_desc desc;
	if (w == NULL)
	{
		return;
	}
	if (ui_view_shown(&a->message.view))
	{
		/* The label has its buffer, which takes what fits. */
		(void)ui_set_text(&a->message.view, DUI_ID_MESSAGE_TEXT, dd_string_cstr(text));
		return;
	}
	memset(&a->message, 0, sizeof a->message);
	a->message.view.def = dui_message_def;
	a->message.view.count = (uint32_t)(sizeof dui_message_def / sizeof dui_message_def[0]);
	a->message.view.size = (uint32_t)sizeof a->message;
	a->message.view.name = dd_string_cstr("message");
	(void)snprintf(a->message.text_buf, sizeof a->message.text_buf, "%s", text);
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr(title);
	desc.flags = UI_DIALOG_MODAL;
	if (ui_dialog_show(w, &a->message.view, message_heard, a, &desc) != DD_OK)
	{
		log_line("the message dialog could not be shown");
	}
}

void dui_report(dui_app* a, const char* message)
{
	if (message == NULL || message[0] == 0)
	{
		return;
	}
	log_line(message);
	(void)snprintf(a->last_message, sizeof a->last_message, "%s", message);
	if (a->headless || a->agent)
	{
		return;
	}
	show_message(a, "dui", message);
}

/* ---- Opening ------------------------------------------------------------------------------------------------------ */

/* The machine back at the prompt in the drive just mounted: what was queued and held let go, its sound started again,
   running. */
static void mounted(dui_app* a)
{
	char line[DUI_PATH_MAX + 32];
	const dd_string root = dos_folder_host_root(a->host);
	(void)snprintf(line, sizeof line, "drive C: is %.*s", width_of(root.len), chars_of(root));
	log_line(line);
	stop_audio(a);
	dui_clear_queues(a);
	dui_end_waits(a);
	dos_machine_start_shell(a->machine);
	if (a->sound_on)
	{
		start_audio(a);
	}
	dui_set_paused(a, false);
	dui_update_title(a);
}

const char* dui_mount(dui_app* a, dd_string folder)
{
	if (a->machine == NULL || a->host == NULL)
	{
		return "There is no emulated drive yet.";
	}
	if (folder.len == 0 || dos_folder_host_set_root(a->host, folder) != DD_OK)
	{
		return "Cannot use that folder as the emulated drive.";
	}
	mounted(a);
	return NULL;
}

static const char* program_error(const dos_machine* m, dd_status status)
{
	if (status == DD_OK)
	{
		return NULL;
	}
	const dd_error* error = dos_machine_error(m);
	return status != DD_NOT_FOUND && error->status == status && error->text[0] != 0 ? error->text
	                                                                                : "Cannot open that DOS program.";
}

const char* dui_open_path(dui_app* a, dd_string path, dd_string args)
{
	sys_file_info info;
	dd_string folder;
	const char* why;
	dd_status status;
	if (a->machine == NULL || a->host == NULL)
	{
		return "There is no emulated drive yet.";
	}
	if (!path_info(path, &info))
	{
		return "Cannot open that path.";
	}
	if (info.kind == SYS_KIND_DIRECTORY)
	{
		return dui_mount(a, path);
	}
	/* A link the folder host can follow to a folder is that folder. */
	if (info.kind == SYS_KIND_LINK && dos_folder_host_set_root(a->host, path) == DD_OK)
	{
		mounted(a);
		return NULL;
	}
	/* Refused before the folder is mounted, which would end whatever is running. */
	if (!is_dos_program(path))
	{
		return "That file is not a DOS program.";
	}
	folder = sys_path_folder(path);
	why = dui_mount(a, folder.len != 0 ? folder : current_folder(a));
	if (why != NULL)
	{
		return why;
	}
	status = dos_machine_run_program(a->machine, sys_path_file_name(path), args);
	dui_update_title(a);
	return program_error(a->machine, status);
}

const char* dui_open_program_in(dui_app* a, dd_string folder, dd_string path, dd_string args)
{
	char dos_path[DUI_PATH_MAX];
	sys_file_info info;
	size_t size = 0;
	size_t got = 0;
	uint8_t* image;
	const char* why;
	if (a->machine == NULL || a->host == NULL)
	{
		return "There is no emulated drive yet.";
	}
	if (!path_info(path, &info) || info.kind == SYS_KIND_DIRECTORY)
	{
		return "Cannot open that path.";
	}
	if (!is_dos_program(path))
	{
		return "That file is not a DOS program.";
	}
	if (sys_file_read_all(path, dd_slice_u8_make(NULL, 0), &size, NULL) != DD_TOO_SMALL || size == 0 ||
	    size > (size_t)DUI_PROGRAM_MAX)
	{
		return "Cannot read that program.";
	}
	image = (uint8_t*)dd_alloc(a->alloc, size);
	if (image == NULL)
	{
		return "Cannot read that program.";
	}
	if (sys_file_read_all(path, dd_slice_u8_make(image, size), &got, NULL) != DD_OK || got != size)
	{
		dd_free(a->alloc, image, size);
		return "Cannot read that program.";
	}
	why = dui_mount(a, folder);
	if (why == NULL)
	{
		const dd_string name = sys_path_file_name(path);
		const int made = snprintf(dos_path, sizeof dos_path, "C:\\%.*s", width_of(name.len), chars_of(name));
		if (made <= 0 || (size_t)made >= sizeof dos_path)
		{
			why = "The DOS program path is too long.";
		}
		else
		{
			const dd_status status = dos_machine_run_image(a->machine, dd_view_u8_make(image, size),
			                                               dd_string_make((const uint8_t*)dos_path, (size_t)made),
			                                               args);
			why = program_error(a->machine, status);
		}
	}
	dd_free(a->alloc, image, size);
	dui_update_title(a);
	return why;
}

void dui_reset(dui_app* a)
{
	if (a->machine == NULL)
	{
		return;
	}
	/* Back to a prompt the user can see and type at, as opening a folder does: a paused machine would keep showing the
	   old picture under a title that says command prompt. */
	dui_clear_queues(a);
	dui_end_waits(a);
	dos_machine_start_shell(a->machine);
	dui_set_paused(a, false);
	dui_update_title(a);
}

static void ask_for(dui_app* a, uint32_t kind, uint64_t token, const char* title)
{
	static const pf_file_filter programs[] = {
		{DD_STR("DOS programs"), DD_STR("*.exe;*.com")},
		{DD_STR("All files"), DD_STR("*.*")},
	};
	pf_file_dialog dialog;
	dd_status status;
	memset(&dialog, 0, sizeof dialog);
	dialog.kind = kind;
	dialog.window = DUI_WINDOW;
	dialog.view = &a->screen.view;
	dialog.token = token;
	dialog.generation = a->screen.view.generation;
	dialog.title = dd_string_cstr(title);
	if (kind == (uint32_t)PF_DIALOG_OPEN)
	{
		dialog.filters.p = programs;
		dialog.filters.len = sizeof programs / sizeof programs[0];
	}
	status = pf_file_dialog_show(&dialog);
	if (status == DD_UNSUPPORTED)
	{
		dui_report(a, "This system has no file dialog: drop a program or a folder on the window, or name one on the "
		              "command line.");
	}
	else if (status != DD_OK && status != DD_LIMIT)
	{
		dui_report(a, "The file dialog could not be shown.");
	}
}

/* A file dialog's answer: the program or the folder chosen, for a showing of the screen that is still the one that
   asked. */
static void dialog_answered(dui_app* a, const ui_posted* posted)
{
	const pf_paths_block* paths;
	if (posted->generation != a->screen.view.generation)
	{
		return;
	}
	paths = pf_paths_check(posted->payload);
	if (paths == NULL || (paths->flags & PF_PATHS_CANCELLED) != 0 || pf_paths_count(paths) == 0)
	{
		return;
	}
	if (!keep_path(a, pf_paths_at(paths, 0)))
	{
		dui_report(a, "That path is too long.");
		return;
	}
	if (posted->token == (uint64_t)TOKEN_OPEN_FOLDER)
	{
		dui_report(a, dui_mount(a, kept_path(a)));
	}
	else if (posted->token == (uint64_t)TOKEN_OPEN_PROGRAM)
	{
		dui_report(a, dui_open_path(a, kept_path(a), none()));
	}
}

/* A program or a folder, which is what a drop can be. */
static void dropped(dui_app* a, dd_view_string paths)
{
	if (paths.len == 0)
	{
		return;
	}
	if (!keep_path(a, paths.p[0]))
	{
		dui_report(a, "That path is too long.");
		return;
	}
	dui_report(a, dui_open_path(a, kept_path(a), none()));
}

/* ---- Commands ----------------------------------------------------------------------------------------------------- */

static uint32_t command_heard(dui_app* a, uint32_t id)
{
	switch (id)
	{
	case DUI_CMD_OPEN_PROGRAM: ask_for(a, (uint32_t)PF_DIALOG_OPEN, TOKEN_OPEN_PROGRAM, "Open Program"); return UI_DONE;
	case DUI_CMD_OPEN_FOLDER: ask_for(a, (uint32_t)PF_DIALOG_FOLDER, TOKEN_OPEN_FOLDER, "Open Folder"); return UI_DONE;
	case DUI_CMD_EXIT:
		/* The window closes as the pass ends, and the run with it. */
		(void)pf_window_close(DUI_WINDOW);
		return UI_DONE;
	case DUI_CMD_RESET: dui_reset(a); return UI_DONE;
	case DUI_CMD_PAUSE: dui_set_paused(a, !a->paused); return UI_DONE;
	case DUI_CMD_SOUND: dui_set_sound(a, !a->sound_on); return UI_DONE;
	case DUI_CMD_ABOUT: show_message(a, "About dui", dui_about); return UI_DONE;
	default: return UI_DEFAULT;
	}
}

/* ---- The views' callbacks ----------------------------------------------------------------------------------------- */

static uint32_t menu_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	(void)view;
	(void)reply;
	if (e->type == (uint16_t)UI_EV_COMMAND)
	{
		return command_heard((dui_app*)ctx, e->id);
	}
	return UI_DEFAULT;
}

static uint32_t screen_heard(void* ctx, ui_view* view, const ui_event* e, ui_reply* reply)
{
	dui_app* a = (dui_app*)ctx;
	switch (e->type)
	{
	case UI_EV_PAINT: paint_screen(a, &e->in.paint); return UI_DONE;
	case UI_EV_KEY: return key_heard(a, e);
	case UI_EV_TEXT: return text_heard(a, e);
	case UI_EV_POINTER: return e->id != 0 ? pointer_heard(a, e) : UI_DEFAULT;
	case UI_EV_COMMAND: return command_heard(a, e->id);
	case UI_Q_SNAPSHOT: return describe_screen(a, reply);
	case UI_Q_DROP:
		ui_reply_effect(reply, e->in.drop.paths.len != 0 ? (uint32_t)UI_EFFECT_LINK : (uint32_t)UI_EFFECT_NONE);
		return UI_ANSWERED;
	case UI_EV_DROP:
		dropped(a, e->in.drop.paths);
		if (reply == NULL)
		{
			return UI_DONE;
		}
		ui_reply_effect(reply, (uint32_t)UI_EFFECT_LINK);
		return UI_ANSWERED;
	case UI_EV_POSTED: dialog_answered(a, &e->in.posted); return UI_DONE;
	case UI_EV_SCALE: ui_update(view, DUI_ID_SCREEN); return UI_DONE;
	default: return UI_DEFAULT;
	}
}

/* ---- The frame ---------------------------------------------------------------------------------------------------- */

void dui_run_frame(dui_app* a, bool sound)
{
	if (a->machine == NULL || dos_machine_exited(a->machine))
	{
		return;
	}
	pump_queues(a);
	(void)dos_machine_exec(a->machine, dos_machine_cycles_per_frame(a->machine));
	a->frames += 1;
	if (sound)
	{
		submit_audio(a);
	}
}

/* The screen takes the keyboard back when nothing has it - at first, before it is laid out, and after a menu or the
   message dialog has gone - and never from what took it: a menu, the menu bar or the dialog. */
static void keep_focus(dui_app* a)
{
	ui_window* w = pf_window_ui(DUI_WINDOW);
	const ui_view* focused;
	if (w == NULL || !ui_view_shown(&a->screen.view))
	{
		return;
	}
	focused = ui_window_focus(w);
	if (focused == NULL || (focused == &a->screen.view && a->screen.view.focus != DUI_ID_SCREEN))
	{
		/* A screen not laid out yet takes the keyboard at a later step. */
		(void)ui_focus(&a->screen.view, DUI_ID_SCREEN);
	}
}

static bool picture_lit(const dui_app* a)
{
	const uint32_t* picture = dui_picture(a);
	const size_t count = (size_t)a->picture_width * (size_t)a->picture_height;
	size_t i;
	for (i = 0; i < count && i < sizeof a->pictures[0] / sizeof a->pictures[0][0]; ++i)
	{
		if ((picture[i] & 0xFFFFFFu) != 0)
		{
			return true;
		}
	}
	return false;
}

/* -test: whether the window presented a frame, and the machine's picture - lit by the prompt by now - reached the
   texture the screen draws; said on standard output where there is one, and in the log; the run ends with 0 for yes. */
static void self_check(dui_app* a)
{
	pf_window_info info;
	char line[256];
	const bool presented = pf_window_get(DUI_WINDOW, &info) == DD_OK && info.frames > 0;
	const bool shown = a->texture.generation != 0 && picture_lit(a);
	const int code = presented && shown ? 0 : 1;
	const int made = snprintf(line, sizeof line,
	                          "dui: the self-check %s: %" PRIu64 " frames run, %" PRIu64 " presented, mode %" PRId32
	                          "x%" PRId32 " at %" PRId32 "x%" PRId32 "%s\n",
	                          code == 0 ? "passed" : "failed", a->frames, presented ? info.frames : (uint64_t)0,
	                          a->layout.width, a->layout.height, a->layout.scale_x, a->layout.scale_y,
	                          shown ? "" : ", and the picture did not reach the screen");
	a->self_check = false;
	if (made > 0)
	{
		const size_t length = (size_t)made < sizeof line ? (size_t)made : sizeof line - 1;
		/* A windowed program run with nothing redirected has no standard output; the log has the line. */
		(void)sys_stream_write(SYS_STREAM_OUT, dd_view_u8_make((const uint8_t*)line, length), NULL);
		line[length > 0 ? length - 1 : 0] = 0;
		log_line(line);
	}
	pf_quit(code);
}

static void app_step(void* ctx)
{
	dui_app* a = (dui_app*)ctx;
	if (a->machine == NULL || dos_machine_exited(a->machine))
	{
		return;
	}
	let_go_lost_keys(a);
	keep_focus(a);
	/* Paused, nothing runs and no time is caught up after. With the sound on, a frame runs when its sound has room. */
	if (a->paused || (a->audio_open && !pf_audio_stream_can_write(&a->audio)))
	{
		return;
	}
	dui_run_frame(a, true);
	dui_show_frame(a);
	if (dos_machine_exited(a->machine))
	{
		/* EXIT at the prompt is what ends the run; a program ending returns to the prompt. An agent's session keeps the
		   window of a machine the emulator stopped, so that the agent can look at it. */
		if (!a->agent || !dos_machine_faulted(a->machine))
		{
			(void)pf_window_close(DUI_WINDOW);
		}
		dui_update_title(a);
		return;
	}
	a->title_frames += 1;
	if (a->title_frames >= (uint32_t)DUI_TITLE_FRAMES)
	{
		a->title_frames = 0;
		dui_update_title(a);
	}
	if (a->self_check && a->frames >= (uint64_t)DUI_CHECK_FRAMES)
	{
		self_check(a);
	}
}

/* ---- The run ------------------------------------------------------------------------------------------------------ */

/* The command line: -r <dir> for drive C:, a program or a folder, and -test; agent mode's switches are the platform's.
   target and root are views of args. */
static void read_command_line(dui_app* a, dd_view_string args, dd_string* target, dd_string* root, bool* has_root)
{
	ui_agent_command_line line;
	size_t i;
	memset(&line, 0, sizeof line);
	for (i = 1; i < args.len; ++i)
	{
		const dd_string arg = args.p[i];
		if (ui_agent_command_line_read(&line, arg))
		{
			continue;
		}
		if (same_letters(arg, "-test") || same_letters(arg, "/test"))
		{
			a->headless = true;
			a->self_check = true;
		}
		else if (same_letters(arg, "-r") && i + 1 < args.len)
		{
			*root = args.p[i + 1];
			*has_root = true;
			i += 1;
		}
		else if (target->len == 0)
		{
			*target = arg;
		}
	}
}

static dd_status make_machine(dui_app* a)
{
	dos_machine_config machine;
	dos_folder_host_config folder;
	dos_host table;
	dd_error error;
	dd_status status;
	memset(&machine, 0, sizeof machine);
	machine.model = DOS_CPU_I386;
	machine.version_major = 5;
	machine.version_minor = 0;
	machine.scratch_size = DUI_MACHINE_SCRATCH;
	machine.alloc = a->alloc;
	status = dos_machine_create(&machine, a->alloc, &a->machine);
	if (status != DD_OK)
	{
		a->machine = NULL;
		log_line("the machine could not be made");
		return status;
	}
	memset(&folder, 0, sizeof folder);
	folder.alloc = a->alloc;
	memset(&error, 0, sizeof error);
	status = dos_folder_host_create(&folder, a->alloc, &a->host, &error);
	if (status != DD_OK)
	{
		a->host = NULL;
		log_line(error.text[0] != 0 ? error.text : "the drive could not be made");
		dos_machine_destroy(a->machine, a->alloc);
		a->machine = NULL;
		return status;
	}
	table = dos_folder_host_table(a->host);
	dos_machine_set_host(a->machine, &table);
	return DD_OK;
}

static void end_machine(dui_app* a)
{
	dos_machine_destroy(a->machine, a->alloc);
	a->machine = NULL;
	dos_folder_host_destroy(a->host, a->alloc);
	a->host = NULL;
}

/* The window - any size, a picture too large for it cropped to its middle, opened in the middle of the screen every
   time, since dui keeps no settings - its slots and its views, the screen with the keyboard. */
static dd_status open_window(dui_app* a)
{
	pf_window_desc desc;
	pf_window_info info;
	ui_window* w;
	dd_status status;
	memset(&desc, 0, sizeof desc);
	desc.title = dd_string_cstr("dui");
	desc.size.width = WINDOW_WIDTH;
	desc.size.height = WINDOW_HEIGHT;
	desc.min_size.width = 1;
	desc.min_size.height = 1;
	desc.flags = (uint32_t)PF_WINDOW_ACCEPTS_DROPS | (a->headless ? (uint32_t)PF_WINDOW_OFFSCREEN : 0u);
	status = pf_window_open(DUI_WINDOW, &desc);
	if (status != DD_OK)
	{
		return status;
	}
	w = pf_window_ui(DUI_WINDOW);
	if (w == NULL)
	{
		return DD_NOT_FOUND;
	}
	ui_window_set_slots(w, (ui_slot_list){dui_slots, sizeof dui_slots / sizeof dui_slots[0]});
	a->menu.view.def = dui_menu_def;
	a->menu.view.count = (uint32_t)(sizeof dui_menu_def / sizeof dui_menu_def[0]);
	a->menu.view.size = (uint32_t)sizeof a->menu;
	a->menu.view.name = dd_string_cstr("menu");
	a->screen.view.def = dui_screen_def;
	a->screen.view.count = (uint32_t)(sizeof dui_screen_def / sizeof dui_screen_def[0]);
	a->screen.view.size = (uint32_t)sizeof a->screen;
	a->screen.view.name = dd_string_cstr("screen");
	a->screen.screen.wants = (uint32_t)(UI_CANVAS_POINTER | UI_CANVAS_HOVER | UI_CANVAS_KEYS | UI_CANVAS_TEXT |
	                                    UI_CANVAS_SNAPSHOT);
	a->screen.screen.cursor = (uint32_t)UI_CURSOR_ARROW;
	status = ui_window_set_view(w, SLOT_MENU, &a->menu.view, menu_heard, a);
	if (status == DD_OK)
	{
		status = ui_window_set_view(w, SLOT_SCREEN, &a->screen.view, screen_heard, a);
	}
	if (status != DD_OK)
	{
		return status;
	}
	a->global_menu = (pf_capabilities() & PF_CAP_GLOBAL_MENU) != 0;
	if (a->global_menu)
	{
		ui_window_show_slot(w, SLOT_MENU, false);
	}
	/* A screen not laid out yet takes the keyboard at the first step. */
	(void)ui_focus(&a->screen.view, DUI_ID_SCREEN);
	a->offscreen = a->headless ||
	               (pf_window_get(DUI_WINDOW, &info) == DD_OK && (info.flags & (uint32_t)PF_WINDOW_OFFSCREEN) != 0);
	return DD_OK;
}

/* A program or a folder on the command line, with -r <dir> as drive C:, or the current folder, so that the user can
   look round from the prompt before starting anything - which is also where one that cannot be opened leaves them,
   rather than at a blank window that ignores the keyboard. */
static void open_command_line(dui_app* a, dd_string target, dd_string root, bool has_root)
{
	if (has_root)
	{
		dui_report(a, target.len == 0 ? dui_mount(a, root) : dui_open_program_in(a, root, target, none()));
	}
	else if (target.len != 0)
	{
		dui_report(a, dui_open_path(a, target, none()));
	}
	if ((!has_root && target.len == 0) || !dos_machine_shell_active(a->machine))
	{
		dui_report(a, dui_mount(a, current_folder(a)));
	}
}

static dd_status app_start(void* ctx, const pf_start* start)
{
	dui_app* a = (dui_app*)ctx;
	const bool headless = a->headless;
	dd_string target = none();
	dd_string root = none();
	bool has_root = false;
	dd_status status;
	memset(a, 0, sizeof *a);
	a->headless = headless;
	a->alloc = pf_allocator();
	a->agent = start->agent;
	read_command_line(a, start->args, &target, &root, &has_root);
	status = make_machine(a);
	if (status != DD_OK)
	{
		return status;
	}
	status = open_window(a);
	if (status != DD_OK)
	{
		end_machine(a);
		return status;
	}
	/* A window nobody sees is not heard either: a test is over in a moment, and an agent's session out of sight turns
	   the sound on through Machine > Sound if it wants it. */
	a->sound_on = !a->offscreen;
	/* With no listener, a sleep only leaves the sound to the device. */
	(void)pf_system_listen(system_heard, a);
	open_command_line(a, target, root, has_root);
	if (a->sound_on)
	{
		start_audio(a);
	}
	commands_changed(a);
	dui_update_title(a);
	return DD_OK;
}

/* What the run made goes as the window does: the keys it holds, the sound, the screen's texture, and the machine and
   its drive. */
static void app_stop(void* ctx)
{
	dui_app* a = (dui_app*)ctx;
	draw_textures* textures = pf_textures();
	dui_clear_queues(a);
	stop_audio(a);
	(void)pf_system_listen(NULL, NULL);
	if (textures != NULL && a->texture.generation != 0)
	{
		draw_textures_remove(textures, a->texture);
	}
	memset(&a->texture, 0, sizeof a->texture);
	end_machine(a);
}

pf_config dui_config(const dd_allocator* alloc, dd_view_string args, bool headless)
{
	pf_config config;
	memset(&config, 0, sizeof config);
	/* A run nobody sees - -test, a test's - keeps no files: with no name, its log is in memory alone. */
	config.name = headless ? none() : dd_string_cstr("dui");
	config.args = args;
	config.alloc = alloc;
	config.render = PF_RENDER_SOFTWARE_DEFAULT;
	config.ui = &dui_tables;
	config.agent = dui_agent_tables();
	config.steps_per_second = DUI_FRAMES_PER_SECOND;
	app.headless = headless;
	return config;
}

pf_app dui_callbacks(void)
{
	pf_app callbacks;
	memset(&callbacks, 0, sizeof callbacks);
	callbacks.ctx = &app;
	callbacks.start = app_start;
	callbacks.step = app_step;
	callbacks.stop = app_stop;
	return callbacks;
}
