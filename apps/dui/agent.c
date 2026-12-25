/* libdos by Zac Walker
 *
 * dui's part of an agent's session: what it tells the model, and the tools it adds to the generic ones for what those
 * cannot reach - opening a program or a folder, typing into the machine a frame at a time and waiting for what the
 * screen shows, the machine's mouse, its frames one by one, and its processor and memory. The tools that act answer
 * with what the window shows, which status says too: what runs, the mode, the drive, how the machine stopped, the mouse
 * and the text screen. A call that waits on the machine holds one of the state's wait records until it is answered. */

#include "dui.h"

#include "libdesktop/sys/time.h"
#include "libdesktop/text/json_write.h"
#include "libdesktop/text/utf.h"
#include "libdos/debug.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* The chords one dos_type names, at the most. */
	CHORDS = 64,
	/* How long the calls wait by default, and the longest any waits, in seconds. */
	OPEN_WAIT_S = 5,
	TYPE_WAIT_S = 10,
	WAIT_WAIT_S = 10,
	MOUSE_WAIT_S = 5,
	MOST_WAIT_S = 600,
	/* The frames a click's answer waits for, which its queue plays out in. */
	MOUSE_FRAMES = 8,
	/* The frames dos_wait waits for, dos_step runs and dos_type holds a key, at the most. */
	WAIT_FRAMES_MOST = 3600,
	STEP_FRAMES_MOST = 600,
	HOLD_FRAMES_MOST = 600,
	/* The bytes dos_debug dumps at the most, and by default. */
	DUMP_MOST = 1024,
	DUMP_DEFAULT = 64,
	/* A line of words beside the screen. */
	WORDS = 640
};

/* ---- What the model is told --------------------------------------------------------------------------------------- */

static const char dui_instructions[] =
	"dui is a DOS program emulator (8086/80186/386, VGA/EGA/CGA, INT 33h mouse, AdLib and PC speaker) with a host folder "
	"mounted as drive C:. Start with status to see the running program, video mode and, in a text mode, the text screen "
	"(or screenshot for graphics modes). Use dos_open to mount a folder or run a .exe/.com (optionally with root and "
	"args), dos_type to type commands or send special/Alt/function keys - held for hold_frames frames, for a game - and "
	"wait for output, dos_wait to wait for screen text or the prompt, dos_mouse to click DOS pixel or text-cell "
	"coordinates, dos_step to pause and advance exact frames, and dos_debug to inspect CPU registers, disassembly and "
	"memory. run_command runs the menus' commands: machine_reset, machine_pause, machine_sound. Call help for details.";

static const char overview_topic[] =
	"Controlling a DOS program in dui:\n"
	"- status reads the running program, prompt status, video mode, cursor, fault/exit state, drive C: folder, mouse "
	"position, dui's last message and (in text modes) the full text screen; snapshot shows the screen as the DOS "
	"screen node, its text the text screen.\n"
	"- dos_open mounts a folder as C: or launches a .exe/.com (with optional root folder, args, wait_text or "
	"wait_prompt).\n"
	"- dos_type types text and/or named keys (including Alt/Ctrl/Shift/F1-F12/arrows directly into DOS, dui's own keys "
	"too) paced frame-by-frame, holds the keys down for hold_frames frames where asked, and can wait for wait_text or "
	"wait_prompt.\n"
	"- dos_wait waits for text to appear/disappear on the text screen, for a program to return to the prompt, or for N "
	"emulated frames.\n"
	"- dos_mouse moves, clicks or drags in DOS pixel (x, y) or text-cell (col, row) coordinates.\n"
	"- dos_step pauses and executes an exact number of emulated frames synchronously.\n"
	"- dos_debug reads 8086/386 registers, DOS memory/handles, disassembly at CS:IP and optional RAM bytes.\n"
	"- keys and type_text type into DOS as a person does, paced the same way, without waiting.\n"
	"- run_command machine_reset returns to the C:\\> prompt; machine_pause toggles pause; machine_sound toggles the "
	"sound; screenshot captures graphics modes.";

static const char keys_topic[] =
	"Key names accepted by dos_type's keys array and by keys (optional ctrl+, shift+, alt+ prefixes):\n"
	"  enter, escape, space, tab, backspace, delete, insert, home, end, page-up, page-down,\n"
	"  up, down, left, right, f1..f12, a..z, 0..9, minus, equals, left-bracket, right-bracket,\n"
	"  backslash, semicolon, quote, grave, comma, period, slash, numpad0..numpad9.\n"
	"Every key reaches the DOS program - Alt+key, F10 and Tab too. keys runs dui's own commands for their keys first "
	"(Ctrl+R resets, F9 pauses; Ctrl+O and Alt+F4 are refused to a session), as a person's keyboard does; dos_type "
	"gives every key to DOS. For holding movement/fire keys over time in games, give dos_type hold_frames.";

/* ---- The tools' descriptions and schemas -------------------------------------------------------------------------- */

static const char open_description[] =
	"Mounts a folder as drive C: and brings up the prompt in it, or runs a .exe/.com program (mounting its folder, or "
	"root when given, as drive C:) with optional command-line args. Optionally waits for wait_text on the text screen or "
	"wait_prompt for the program to finish.";

static const char open_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"path\":{\"type\":\"string\",\"minLength\":1,\"description\":\"Full path of a .exe, .com, or folder\"},"
	"\"root\":{\"type\":\"string\",\"description\":\"Optional host folder to mount as drive C: while running path from "
	"its image (like -r)\"},"
	"\"args\":{\"type\":\"string\",\"description\":\"Optional command-line arguments passed to the DOS program\"},"
	"\"wait_text\":{\"type\":\"string\",\"description\":\"Wait until this text appears on the text screen "
	"(case-insensitive)\"},"
	"\"wait_prompt\":{\"type\":\"boolean\",\"description\":\"Wait until the program exits back to the C:\\\\> "
	"prompt\"},"
	"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":60,\"description\":\"Max seconds to wait when wait_text "
	"or wait_prompt is given (default 5)\"}},"
	"\"required\":[\"path\"],\"additionalProperties\":false}";

static const char type_description[] =
	"Injects text and/or named keys directly into the emulated DOS keyboard controller, paced frame-by-frame so neither "
	"the 8042 queue nor the BIOS buffer overflows. Alt+key chords, F10 and dui's own keys go directly to the DOS program. "
	"hold_frames holds each of keys down for that many frames, as a game's movement or fire keys are held. Waits after "
	"typing for wait_text or wait_prompt, or else until the keys have played out.";

static const char type_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"text\":{\"type\":\"string\",\"description\":\"Text to type (\\\\n or \\\\r presses Enter, \\\\t Tab, \\\\b "
	"Backspace)\"},"
	"\"keys\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Named keys or chords to press after "
	"text, e.g. [\\\"f1\\\",\\\"down\\\",\\\"alt+x\\\",\\\"enter\\\"]\"},"
	"\"hold_frames\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":600,\"description\":\"Frames to hold each of keys "
	"down before letting it go (default 0: pressed in one frame, let go in the next)\"},"
	"\"wait_text\":{\"type\":\"string\",\"description\":\"Wait until this text appears on the text screen after "
	"typing\"},"
	"\"wait_prompt\":{\"type\":\"boolean\",\"description\":\"Wait until the program returns to the C:\\\\> prompt after "
	"typing\"},"
	"\"wait_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":60,\"description\":\"Max seconds to wait (default "
	"10)\"}},"
	"\"additionalProperties\":false}";

static const char wait_description[] =
	"Waits until text appears (text) or disappears (gone) on the DOS text screen, the program returns to the C:\\> "
	"prompt (prompt), or a number of emulated frames elapse (frames), then returns the updated state and text screen.";

static const char wait_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"text\":{\"type\":\"string\",\"description\":\"Substring to wait for on the text screen (case-insensitive)\"},"
	"\"gone\":{\"type\":\"string\",\"description\":\"Substring to wait to disappear from the text screen\"},"
	"\"prompt\":{\"type\":\"boolean\",\"description\":\"Wait until the C:\\\\> command prompt is active\"},"
	"\"frames\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":3600,\"description\":\"Wait until at least this many "
	"emulated frames have elapsed\"},"
	"\"timeout_s\":{\"type\":\"number\",\"minimum\":0,\"maximum\":60,\"description\":\"Max seconds to wait (default "
	"10)\"}},"
	"\"additionalProperties\":false}";

static const char mouse_description[] =
	"Moves, clicks, double-clicks, presses, releases or drags the emulated INT 33h mouse directly in DOS coordinates: "
	"either graphics pixels (x, y) or 0-based text cells (col, row) in text modes.";

static const char mouse_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"action\":{\"type\":\"string\",\"enum\":[\"move\",\"click\",\"double_click\",\"right_click\",\"middle_click\","
	"\"down\",\"up\",\"drag\"],\"description\":\"Mouse action (default click)\"},"
	"\"x\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"DOS framebuffer X pixel\"},"
	"\"y\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"DOS framebuffer Y pixel\"},"
	"\"col\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"0-based text column (text modes only)\"},"
	"\"row\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"0-based text row (text modes only)\"},"
	"\"to_x\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"Destination X pixel for drag\"},"
	"\"to_y\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"Destination Y pixel for drag\"},"
	"\"to_col\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"Destination text column for drag\"},"
	"\"to_row\":{\"type\":\"integer\",\"minimum\":0,\"description\":\"Destination text row for drag\"},"
	"\"button\":{\"type\":\"string\",\"enum\":[\"left\",\"right\",\"middle\"],\"description\":\"Mouse button for down, "
	"up or drag (default left)\"}},"
	"\"additionalProperties\":false}";

static const char step_description[] =
	"Executes an exact number of emulated frames (60 Hz) synchronously and redraws the screen. Leaves the machine paused "
	"by default (pause_after=true) for deterministic frame-by-frame inspection or control.";

static const char step_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"frames\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":600,\"description\":\"Number of frames to execute "
	"(default 1)\"},"
	"\"pause_after\":{\"type\":\"boolean\",\"description\":\"Leave the machine paused after stepping (default "
	"true)\"}},"
	"\"additionalProperties\":false}";

static const char debug_description[] =
	"Reads the emulated 8086/386 CPU registers, flags, DOS memory and open files, disassembly around CS:IP, and "
	"optionally a hex/ASCII dump of real-mode memory at segment:offset. Side-effect free.";

static const char debug_schema[] =
	"{\"type\":\"object\",\"properties\":{"
	"\"segment\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":65535,\"description\":\"Real-mode segment for "
	"optional memory dump\"},"
	"\"offset\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":65535,\"description\":\"Offset within segment "
	"(default 0)\"},"
	"\"length\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1024,\"description\":\"Number of bytes to read when "
	"segment or offset is given (default 64)\"}},"
	"\"additionalProperties\":false}";

/* ---- Small things ------------------------------------------------------------------------------------------------- */

static dd_string cstr(const char* s)
{
	return dd_string_cstr(s);
}

static dd_string none(void)
{
	return dd_string_make(NULL, 0);
}

static int width_of(size_t length)
{
	return length < (size_t)INT32_MAX ? (int)length : (int)INT32_MAX;
}

static const char* chars_of(dd_string text)
{
	return text.p != NULL ? (const char*)text.p : "";
}

static void add(ld_string_buf* text, const char* words)
{
	ld_string_buf_add(text, cstr(words));
}

static void fail(ui_agent_call* call, const char* why)
{
	ui_agent_result_fail(ui_agent_call_result(call), cstr(why));
}

static uint8_t folded(uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c - 'A' + 'a') : c;
}

/* Whether text holds words, ignoring the case of ASCII letters; empty words are in any text. */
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
		size_t k = 0;
		while (k < length && folded(text.p[i + k]) == folded((uint8_t)words[k]))
		{
			k += 1;
		}
		if (k == length)
		{
			return true;
		}
	}
	return false;
}

/* A number argument as a whole number held to [low, high]; fallback where it is absent. */
static int64_t whole(const ui_agent_call* call, const char* name, int64_t fallback, int64_t low, int64_t high)
{
	double value = 0.0;
	if (!ui_agent_arg_number(call, cstr(name), &value))
	{
		return fallback;
	}
	if (!(value >= (double)low))
	{
		return low;
	}
	if (value > (double)high)
	{
		return high;
	}
	return (int64_t)value;
}

/* A number of seconds argument as milliseconds, held to what any call waits. */
static uint32_t milliseconds(const ui_agent_call* call, const char* name, int32_t fallback_s)
{
	double seconds = 0.0;
	if (!ui_agent_arg_number(call, cstr(name), &seconds))
	{
		seconds = (double)fallback_s;
	}
	if (!(seconds >= 0.0))
	{
		seconds = 0.0;
	}
	if (seconds > (double)MOST_WAIT_S)
	{
		seconds = (double)MOST_WAIT_S;
	}
	return (uint32_t)(seconds * 1000.0);
}

static bool at_prompt(const dos_machine* m)
{
	return dos_machine_shell_active(m) && !dos_machine_program_running(m);
}

/* ---- What the window shows ---------------------------------------------------------------------------------------- */

/* What runs, its mode, whether it is paused and heard, the drive, how the machine stopped, its frame, the mouse and, in
   a text mode, the text screen: as members of json's open object, and as words - the screen among them where asked. */
static void write_view(dui_app* a, txt_json_writer* json, ld_string_buf* text, bool screen_in_words)
{
	const dos_machine* m = a->machine;
	const dd_error* error;
	dos_video_info video;
	dos_mouse_info mouse;
	dd_string name;
	char mode[16];
	char words[WORDS];
	int made;
	if (m == NULL)
	{
		add(text, "The emulator is not running.");
		return;
	}
	dos_machine_video(m, &video);
	dos_machine_mouse(m, &mouse);
	error = dos_machine_error(m);
	(void)snprintf(mode, sizeof mode, "%02" PRIX32 "h", (uint32_t)video.mode);
	txt_json_writer_member_text(json, cstr("program"), dos_machine_program_name(m));
	txt_json_writer_member_boolean(json, cstr("prompt"), at_prompt(m));
	txt_json_writer_member_text(json, cstr("mode"), cstr(mode));
	txt_json_writer_member_text(json, cstr("render_mode"), cstr(video.text ? "text" : "graphics"));
	txt_json_writer_member_integer(json, cstr("width"), video.width);
	txt_json_writer_member_integer(json, cstr("height"), video.height);
	txt_json_writer_member_boolean(json, cstr("paused"), a->paused);
	txt_json_writer_member_boolean(json, cstr("sound"), a->sound_on);
	txt_json_writer_member_text(json, cstr("drive"), a->host != NULL ? dos_folder_host_root(a->host) : none());
	txt_json_writer_member_boolean(json, cstr("faulted"), dos_machine_faulted(m));
	txt_json_writer_member_boolean(json, cstr("exited"), dos_machine_exited(m));
	txt_json_writer_member_integer(json, cstr("exit_code"), dos_machine_exit_code(m));
	if (error->text[0] != 0)
	{
		txt_json_writer_member_text(json, cstr("error"), cstr(error->text));
	}
	if (a->last_message[0] != 0)
	{
		txt_json_writer_member_text(json, cstr("message"), cstr(a->last_message));
	}
	txt_json_writer_member_integer(json, cstr("frame"), (int64_t)a->frames);
	txt_json_writer_member_integer(json, cstr("cycles"), (int64_t)dos_machine_cycles(m));
	txt_json_writer_key(json, cstr("mouse"));
	txt_json_writer_object(json);
	txt_json_writer_member_integer(json, cstr("x"), mouse.x);
	txt_json_writer_member_integer(json, cstr("y"), mouse.y);
	txt_json_writer_member_integer(json, cstr("buttons"), mouse.buttons);
	txt_json_writer_end_object(json);

	name = dui_running(m);
	made = snprintf(words, sizeof words, "%.*s in mode %s, %" PRId32 "x%" PRId32 "%s%s", width_of(name.len),
	                chars_of(name), mode, video.width, video.height, a->paused ? ", paused" : "",
	                a->sound_on ? ", sound on" : "");
	if (made > 0)
	{
		add(text, words);
	}
	if (dos_machine_faulted(m))
	{
		add(text, ", FAULTED: ");
		add(text, error->text);
	}
	if (video.text)
	{
		const dd_string screen = dui_screen_text(a);
		txt_json_writer_member_integer(json, cstr("text_columns"), video.columns);
		txt_json_writer_member_integer(json, cstr("text_rows"), video.rows);
		txt_json_writer_member_integer(json, cstr("cursor_x"), video.cursor_column);
		txt_json_writer_member_integer(json, cstr("cursor_y"), video.cursor_row);
		txt_json_writer_member_text(json, cstr("screen"), screen);
		if (screen_in_words)
		{
			add(text, ". The screen:\n");
			ld_string_buf_add(text, screen);
		}
	}
}

/* The answer of a tool that acted: what the window shows, and whether what a call waited for came. */
static void view_result(dui_app* a, ui_agent_result* r, bool waited, bool matched)
{
	txt_json_writer* json = ui_agent_result_json(r);
	txt_json_writer_object(json);
	if (waited)
	{
		txt_json_writer_member_boolean(json, cstr("matched"), matched);
	}
	write_view(a, json, &r->text, true);
	txt_json_writer_end_object(json);
}

/* ---- Waiting on the machine --------------------------------------------------------------------------------------- */

dui_wait* dui_take_wait(dui_app* a, uint64_t now_ns, uint32_t timeout_ms)
{
	size_t i;
	for (i = 0; i < (size_t)DUI_WAITS; ++i)
	{
		dui_wait* w = &a->waits[i];
		/* A call the client cancelled is never answered, so its record is free once its wait would have run out. */
		if (!w->used || now_ns > w->expires_ns)
		{
			const uint32_t generation = w->generation + 1u;
			memset(w, 0, sizeof *w);
			w->used = true;
			w->generation = generation != 0 ? generation : 1u;
			w->expires_ns = now_ns + ((uint64_t)timeout_ms + UINT64_C(5000)) * UINT64_C(1000000);
			return w;
		}
	}
	return NULL;
}

uintptr_t dui_wait_key(const dui_app* a, const dui_wait* w)
{
	return (uintptr_t)w->generation * (uintptr_t)DUI_WAITS + (uintptr_t)(w - a->waits);
}

dui_wait* dui_wait_of(dui_app* a, uintptr_t key)
{
	dui_wait* w = &a->waits[key % (uintptr_t)DUI_WAITS];
	return w->used && dui_wait_key(a, w) == key ? w : NULL;
}

static dui_wait* take_wait(dui_app* a, uint32_t timeout_ms)
{
	return dui_take_wait(a, sys_monotonic_ns(), timeout_ms);
}

static void keep_words(char* out, dd_string words)
{
	if (words.len != 0 && words.len < (size_t)DUI_WAIT_TEXT)
	{
		memcpy(out, words.p, words.len);
	}
	out[words.len < (size_t)DUI_WAIT_TEXT ? words.len : 0] = 0;
}

bool dui_wait_matched(dui_app* a, const dui_wait* w)
{
	dd_string screen;
	if (w->ended || a->machine == NULL || !dui_queues_empty(a))
	{
		return false;
	}
	if (w->has_frame && a->frames < w->frame)
	{
		return false;
	}
	if (w->prompt && !at_prompt(a->machine))
	{
		return false;
	}
	if (w->text[0] == 0 && w->gone[0] == 0)
	{
		return true;
	}
	screen = dui_screen_text(a);
	if (w->text[0] != 0 && !holds(screen, w->text))
	{
		return false;
	}
	return w->gone[0] == 0 || !holds(screen, w->gone);
}

void dui_end_waits(dui_app* a)
{
	size_t i;
	for (i = 0; i < (size_t)DUI_WAITS; ++i)
	{
		if (a->waits[i].used)
		{
			a->waits[i].ended = true;
		}
	}
}

/* A stopped machine, or a reset or a mount, ends the wait, but only the requested condition can match it - which a
   stale key's never does. */
static bool wait_ready(void* ctx)
{
	dui_app* a = dui_app_get();
	const dui_wait* w = dui_wait_of(a, (uintptr_t)ctx);
	return a->machine == NULL || dos_machine_exited(a->machine) || dos_machine_faulted(a->machine) ||
	       (w != NULL && (w->ended || dui_wait_matched(a, w)));
}

/* A stale key's call has run past its time, and its record, another call's now, is left alone. */
static void wait_answer(void* ctx, bool ready, ui_agent_result* result)
{
	dui_app* a = dui_app_get();
	dui_wait* w = dui_wait_of(a, (uintptr_t)ctx);
	const bool ended = w != NULL && w->ended;
	const bool matched = ready && w != NULL && dui_wait_matched(a, w);
	if (w != NULL)
	{
		w->used = false;
	}
	if (!matched)
	{
		ui_agent_result_say(result,
		                    cstr(ended   ? "The machine was reset, or a folder mounted, before the condition was met. "
		                         : ready ? "The machine stopped before the condition was met. "
		                                 : "The wait ran out first. "));
	}
	view_result(a, result, true, matched);
}

static void answer_when_ready(ui_agent_call* call, dui_app* a, const dui_wait* w, uint32_t timeout_ms)
{
	void* const key = (void*)dui_wait_key(a, w);
	ui_agent_call_answer_when(call, wait_ready, key, 0, timeout_ms, false, wait_answer, key);
}

static const char too_many_waits[] = "Too many calls wait on the machine at once: let one answer first.";
static const char too_long_words[] = "The words to wait for are longer than 255 bytes.";

/* ---- dos_open ----------------------------------------------------------------------------------------------------- */

static void run_open(void* ctx, ui_agent_call* call)
{
	dui_app* a = dui_app_get();
	const dd_string path = ui_agent_arg_text(call, cstr("path"), none());
	const dd_string root = ui_agent_arg_text(call, cstr("root"), none());
	const dd_string args = ui_agent_arg_text(call, cstr("args"), none());
	const dd_string wait_text = ui_agent_arg_text(call, cstr("wait_text"), none());
	const bool wait_prompt = ui_agent_arg_flag(call, cstr("wait_prompt"), false);
	const uint32_t timeout_ms = milliseconds(call, "wait_s", OPEN_WAIT_S);
	dui_wait* w = NULL;
	const char* why;
	(void)ctx;
	if (a->machine == NULL)
	{
		fail(call, "The emulator is not running.");
		return;
	}
	if (path.len == 0)
	{
		fail(call, "path names a .exe, a .com or a folder.");
		return;
	}
	if (wait_text.len >= (size_t)DUI_WAIT_TEXT)
	{
		fail(call, too_long_words);
		return;
	}
	if (wait_text.len != 0 || wait_prompt)
	{
		w = take_wait(a, timeout_ms);
		if (w == NULL)
		{
			fail(call, too_many_waits);
			return;
		}
	}
	why = root.len == 0 ? dui_open_path(a, path, args) : dui_open_program_in(a, root, path, args);
	if (why != NULL)
	{
		if (w != NULL)
		{
			w->used = false;
		}
		fail(call, why);
		return;
	}
	if (w == NULL)
	{
		view_result(a, ui_agent_call_result(call), false, false);
		return;
	}
	keep_words(w->text, wait_text);
	w->prompt = wait_prompt;
	/* The mount the open made ended every wait, this call's own among them, which watches the session it started. */
	w->ended = false;
	answer_when_ready(call, a, w, timeout_ms);
}

/* ---- dos_type ----------------------------------------------------------------------------------------------------- */

/* The text's characters as chords: counted into *need, or queued where queue is set. False, with the character that
   no key types in *bad, where one cannot be typed. '\r' with the '\n' after it is one Enter. */
static bool type_text(dui_app* a, dd_string text, bool queue, size_t* need, uint32_t* bad)
{
	size_t at = 0;
	while (at < text.len)
	{
		const uint32_t c = txt_utf8_pop(text, &at);
		dos_machine_key key = DOS_KEY_NONE;
		bool shift = false;
		if (c == '\r')
		{
			if (at < text.len && text.p[at] == '\n')
			{
				at += 1;
			}
			key = DOS_KEY_ENTER;
		}
		else if (!dui_character_key(c, &key, &shift))
		{
			*bad = c;
			return false;
		}
		*need += dui_chord_entries(false, shift, false, 0);
		if (queue)
		{
			(void)dui_queue_chord(a, key, false, shift, false, 0);
		}
	}
	return true;
}

/* The chords named, as type_text: false, with the chord that is no key or no key of the machine's in *bad, where one
   cannot be pressed, and *unknown whether it is no key at all. */
static bool type_keys(dui_app* a, dd_view_string chords, uint32_t hold, bool queue, size_t* need, size_t* bad,
                      bool* unknown)
{
	size_t i;
	for (i = 0; i < chords.len; ++i)
	{
		uint16_t key = 0;
		uint16_t mods = 0;
		dos_machine_key machine_key;
		bool ctrl;
		bool shift;
		bool alt;
		if (!ui_agent_parse_key_chord(chords.p[i], &key, &mods))
		{
			*bad = i;
			*unknown = true;
			return false;
		}
		machine_key = dui_key_of(key);
		if (machine_key == DOS_KEY_NONE)
		{
			*bad = i;
			*unknown = false;
			return false;
		}
		ctrl = (mods & UI_MOD_CTRL) != 0;
		shift = (mods & UI_MOD_SHIFT) != 0;
		alt = (mods & UI_MOD_ALT) != 0;
		*need += dui_chord_entries(ctrl, shift, alt, hold);
		if (queue)
		{
			(void)dui_queue_chord(a, machine_key, ctrl, shift, alt, hold);
		}
	}
	return true;
}

static void run_type(void* ctx, ui_agent_call* call)
{
	dui_app* a = dui_app_get();
	const dd_string text = ui_agent_arg_text(call, cstr("text"), none());
	const dd_string wait_text = ui_agent_arg_text(call, cstr("wait_text"), none());
	const bool wait_prompt = ui_agent_arg_flag(call, cstr("wait_prompt"), false);
	const uint32_t hold = (uint32_t)whole(call, "hold_frames", 0, 0, HOLD_FRAMES_MOST);
	dd_string chords[CHORDS];
	const size_t chord_count = ui_agent_arg_texts(call, cstr("keys"), dd_slice_string_make(chords, CHORDS));
	char words[WORDS];
	size_t need = 0;
	uint32_t bad_character = 0;
	size_t bad_chord = 0;
	bool unknown = false;
	uint32_t timeout_ms;
	dui_wait* w;
	(void)ctx;
	if (a->machine == NULL)
	{
		fail(call, "The emulator is not running.");
		return;
	}
	if (a->paused)
	{
		fail(call, "The machine is paused: resume with run_command machine_pause first.");
		return;
	}
	if (text.len == 0 && chord_count == 0)
	{
		fail(call, "Provide text, keys, or both for dos_type.");
		return;
	}
	if (chord_count > (size_t)CHORDS)
	{
		fail(call, "At most 64 keys a call: press the rest in another.");
		return;
	}
	if (wait_text.len >= (size_t)DUI_WAIT_TEXT)
	{
		fail(call, too_long_words);
		return;
	}
	/* Everything is checked before anything is queued: a call that cannot type all it was given types none of it. */
	if (!type_text(a, text, false, &need, &bad_character))
	{
		(void)snprintf(words, sizeof words, "Cannot map character U+%04" PRIX32 " to a DOS key.", bad_character);
		fail(call, words);
		return;
	}
	const dd_view_string named = dd_view_string_make(chords, chord_count);
	if (!type_keys(a, named, hold, false, &need, &bad_chord, &unknown))
	{
		if (unknown)
		{
			(void)snprintf(words, sizeof words, "Unknown key chord '%.*s'.", width_of(chords[bad_chord].len),
			               chars_of(chords[bad_chord]));
		}
		else
		{
			(void)snprintf(words, sizeof words, "Key '%.*s' has no DOS mapping.", width_of(chords[bad_chord].len),
			               chars_of(chords[bad_chord]));
		}
		fail(call, words);
		return;
	}
	if (need > dui_key_room(a))
	{
		fail(call, "Too much to type at once: type the rest after this call answers.");
		return;
	}
	/* Time enough for the keys to play out a frame each, and more. */
	timeout_ms = milliseconds(call, "wait_s", TYPE_WAIT_S);
	if ((uint64_t)need * 50u + 1000u > (uint64_t)timeout_ms)
	{
		timeout_ms = (uint32_t)((uint64_t)need * 50u + 1000u);
	}
	w = take_wait(a, timeout_ms);
	if (w == NULL)
	{
		fail(call, too_many_waits);
		return;
	}
	need = 0;
	(void)type_text(a, text, true, &need, &bad_character);
	(void)type_keys(a, named, hold, true, &need, &bad_chord, &unknown);
	keep_words(w->text, wait_text);
	w->prompt = wait_prompt;
	/* With nothing to wait for, the answer comes two frames after the keys play out, so the screen shows what they
	   did. */
	if (wait_text.len == 0 && !wait_prompt)
	{
		w->has_frame = true;
		w->frame = a->frames + (uint64_t)a->key_count + 2u;
	}
	answer_when_ready(call, a, w, timeout_ms);
}

/* ---- dos_wait ----------------------------------------------------------------------------------------------------- */

static void run_wait(void* ctx, ui_agent_call* call)
{
	dui_app* a = dui_app_get();
	const dd_string text = ui_agent_arg_text(call, cstr("text"), none());
	const dd_string gone = ui_agent_arg_text(call, cstr("gone"), none());
	const bool prompt = ui_agent_arg_flag(call, cstr("prompt"), false);
	const bool has_frames = ui_agent_arg_has(call, cstr("frames"));
	const int64_t frames = whole(call, "frames", 1, 1, WAIT_FRAMES_MOST);
	const uint32_t timeout_ms = milliseconds(call, "timeout_s", WAIT_WAIT_S);
	dui_wait* w;
	(void)ctx;
	if (a->machine == NULL)
	{
		fail(call, "The emulator is not running.");
		return;
	}
	if (text.len == 0 && gone.len == 0 && !prompt && !has_frames)
	{
		fail(call, "Specify at least one condition: text, gone, prompt, or frames.");
		return;
	}
	if (text.len >= (size_t)DUI_WAIT_TEXT || gone.len >= (size_t)DUI_WAIT_TEXT)
	{
		fail(call, too_long_words);
		return;
	}
	w = take_wait(a, timeout_ms);
	if (w == NULL)
	{
		fail(call, too_many_waits);
		return;
	}
	keep_words(w->text, text);
	keep_words(w->gone, gone);
	w->prompt = prompt;
	if (has_frames)
	{
		w->has_frame = true;
		w->frame = a->frames + (uint64_t)frames;
	}
	answer_when_ready(call, a, w, timeout_ms);
}

/* ---- dos_mouse ---------------------------------------------------------------------------------------------------- */

typedef enum mouse_action
{
	MOUSE_MOVE,
	MOUSE_CLICK,
	MOUSE_DOUBLE_CLICK,
	MOUSE_RIGHT_CLICK,
	MOUSE_MIDDLE_CLICK,
	MOUSE_DOWN,
	MOUSE_UP,
	MOUSE_DRAG,
	MOUSE_ACTION_COUNT
} mouse_action;

static const char* const mouse_actions[MOUSE_ACTION_COUNT] = {"move",         "click", "double_click", "right_click",
                                                              "middle_click", "down",  "up",           "drag"};

/* A point named by x and y, in the picture's pixels, or by col and row, the middle of a text cell, held to the screen:
   whether one was named; false with the words why in *why for a cell in a graphics mode. */
static bool mouse_point(const ui_agent_call* call, const dos_video_info* video, const char* kx, const char* ky,
                        const char* kcol, const char* krow, int32_t* x, int32_t* y, const char** why)
{
	if (ui_agent_arg_has(call, cstr(kcol)) || ui_agent_arg_has(call, cstr(krow)))
	{
		int64_t column;
		int64_t row;
		if (!video->text || video->columns == 0 || video->rows == 0)
		{
			*why = "col/row coordinates are only valid in text modes; use x/y pixels instead.";
			return false;
		}
		column = whole(call, kcol, 0, 0, (int64_t)video->columns - 1);
		row = whole(call, krow, 0, 0, (int64_t)video->rows - 1);
		*x = (int32_t)((column * video->width + video->width / 2) / (int64_t)video->columns);
		*y = (int32_t)((row * video->height + video->height / 2) / (int64_t)video->rows);
		return true;
	}
	if (ui_agent_arg_has(call, cstr(kx)) || ui_agent_arg_has(call, cstr(ky)))
	{
		*x = (int32_t)whole(call, kx, 0, 0, video->width > 1 ? video->width - 1 : 0);
		*y = (int32_t)whole(call, ky, 0, 0, video->height > 1 ? video->height - 1 : 0);
		return true;
	}
	return false;
}

/* A mouse event after frames_wait frames: to x, y where moves is set, then button pressed or let go, if any. */
static dui_queued_mouse mouse_event(uint8_t frames_wait, bool moves, int32_t x, int32_t y, dui_button button, bool down)
{
	dui_queued_mouse event;
	memset(&event, 0, sizeof event);
	event.x = x;
	event.y = y;
	event.moves = (uint8_t)(moves ? 1 : 0);
	event.button = (uint8_t)button;
	event.down = (uint8_t)(down ? 1 : 0);
	event.frames_wait = frames_wait;
	return event;
}

/* The driver's button a name gives: false for one that names none. */
static bool button_named(dd_string name, dui_button* button)
{
	if (dd_string_eq(name, cstr("left")))
	{
		*button = DUI_BUTTON_LEFT;
		return true;
	}
	if (dd_string_eq(name, cstr("right")))
	{
		*button = DUI_BUTTON_RIGHT;
		return true;
	}
	if (dd_string_eq(name, cstr("middle")))
	{
		*button = DUI_BUTTON_MIDDLE;
		return true;
	}
	return false;
}

static void run_mouse(void* ctx, ui_agent_call* call)
{
	dui_app* a = dui_app_get();
	const dd_string action_name = ui_agent_arg_text(call, cstr("action"), cstr("click"));
	const dd_string button_name = ui_agent_arg_text(call, cstr("button"), cstr("left"));
	dos_video_info video;
	const char* why = NULL;
	uint32_t action = (uint32_t)MOUSE_ACTION_COUNT;
	dui_button button = DUI_BUTTON_NONE;
	dui_button click_button;
	int32_t x = 0;
	int32_t y = 0;
	int32_t to_x = 0;
	int32_t to_y = 0;
	bool has_start;
	uint32_t i;
	dui_wait* w;
	(void)ctx;
	if (a->machine == NULL)
	{
		fail(call, "The emulator is not running.");
		return;
	}
	for (i = 0; i < (uint32_t)MOUSE_ACTION_COUNT; ++i)
	{
		if (dd_string_eq(action_name, cstr(mouse_actions[i])))
		{
			action = i;
		}
	}
	if (action == (uint32_t)MOUSE_ACTION_COUNT)
	{
		fail(call, "action is move, click, double_click, right_click, middle_click, down, up or drag.");
		return;
	}
	if (!button_named(button_name, &button))
	{
		fail(call, "button is left, right or middle.");
		return;
	}
	dos_machine_video(a->machine, &video);
	has_start = mouse_point(call, &video, "x", "y", "col", "row", &x, &y, &why);
	if (why != NULL)
	{
		fail(call, why);
		return;
	}
	if ((action == (uint32_t)MOUSE_MOVE || action == (uint32_t)MOUSE_DRAG) && !has_start)
	{
		fail(call, "Provide x/y or col/row coordinates for this mouse action.");
		return;
	}
	if (action == (uint32_t)MOUSE_MOVE)
	{
		dos_machine_mouse_move(a->machine, x, y);
		view_result(a, ui_agent_call_result(call), false, false);
		return;
	}
	if (action == (uint32_t)MOUSE_DOWN || action == (uint32_t)MOUSE_UP)
	{
		if (has_start)
		{
			dos_machine_mouse_move(a->machine, x, y);
		}
		dos_machine_mouse_button(a->machine, (uint32_t)button, action == (uint32_t)MOUSE_DOWN);
		view_result(a, ui_agent_call_result(call), false, false);
		return;
	}
	if (a->paused)
	{
		fail(call, "The machine is paused: resume first or use down/up with dos_step.");
		return;
	}
	if (action == (uint32_t)MOUSE_DRAG &&
	    !mouse_point(call, &video, "to_x", "to_y", "to_col", "to_row", &to_x, &to_y, &why))
	{
		fail(call, why != NULL ? why : "Provide to_x/to_y or to_col/to_row for drag.");
		return;
	}
	if ((size_t)DUI_MOUSE_QUEUE - a->mouse_count < 4u)
	{
		fail(call, "The mouse is busy: wait for what it is doing first.");
		return;
	}
	w = take_wait(a, (uint32_t)MOUSE_WAIT_S * 1000u);
	if (w == NULL)
	{
		fail(call, too_many_waits);
		return;
	}
	if (action == (uint32_t)MOUSE_DRAG)
	{
		(void)dui_queue_mouse(a, mouse_event(0, true, x, y, button, true));
		(void)dui_queue_mouse(a, mouse_event(2, true, (x + to_x) / 2, (y + to_y) / 2, DUI_BUTTON_NONE, false));
		(void)dui_queue_mouse(a, mouse_event(2, true, to_x, to_y, DUI_BUTTON_NONE, false));
		(void)dui_queue_mouse(a, mouse_event(2, true, to_x, to_y, button, false));
	}
	else
	{
		/* A click with no point is where the mouse is. */
		click_button = action == (uint32_t)MOUSE_RIGHT_CLICK    ? DUI_BUTTON_RIGHT
		               : action == (uint32_t)MOUSE_MIDDLE_CLICK ? DUI_BUTTON_MIDDLE
		                                                        : button;
		(void)dui_queue_mouse(a, mouse_event(0, has_start, x, y, click_button, true));
		(void)dui_queue_mouse(a, mouse_event(2, has_start, x, y, click_button, false));
		if (action == (uint32_t)MOUSE_DOUBLE_CLICK)
		{
			(void)dui_queue_mouse(a, mouse_event(2, has_start, x, y, click_button, true));
			(void)dui_queue_mouse(a, mouse_event(2, has_start, x, y, click_button, false));
		}
	}
	w->has_frame = true;
	w->frame = a->frames + (uint64_t)MOUSE_FRAMES;
	answer_when_ready(call, a, w, (uint32_t)MOUSE_WAIT_S * 1000u);
}

/* ---- dos_step ----------------------------------------------------------------------------------------------------- */

static void run_step(void* ctx, ui_agent_call* call)
{
	dui_app* a = dui_app_get();
	const int64_t frames = whole(call, "frames", 1, 1, STEP_FRAMES_MOST);
	const bool pause_after = ui_agent_arg_flag(call, cstr("pause_after"), true);
	int64_t i;
	(void)ctx;
	if (a->machine == NULL)
	{
		fail(call, "The emulator is not running.");
		return;
	}
	for (i = 0; i < frames && !dos_machine_exited(a->machine); ++i)
	{
		dui_run_frame(a, false);
	}
	dui_set_paused(a, pause_after);
	dui_show_frame(a);
	dui_update_title(a);
	view_result(a, ui_agent_call_result(call), false, false);
}

/* ---- dos_debug ---------------------------------------------------------------------------------------------------- */

/* length bytes of memory from segment:offset, as hex and as ASCII, held to the machine's address space. */
static void dump_memory(dui_app* a, const ui_agent_call* call, const dos_debug_state* state, txt_json_writer* json,
                        ui_agent_result* r)
{
	static const char digits[] = "0123456789ABCDEF";
	const uint32_t segment = (uint32_t)whole(call, "segment", state->ds, 0, 0xFFFF);
	const uint32_t offset = (uint32_t)whole(call, "offset", 0, 0, 0xFFFF);
	const uint32_t linear = segment * 16u + offset;
	size_t length = (size_t)whole(call, "length", DUMP_DEFAULT, 1, DUMP_MOST);
	uint8_t bytes[DUMP_MOST];
	char hex[DUMP_MOST * 3];
	char ascii[DUMP_MOST + 1];
	char line[96];
	size_t at = 0;
	size_t i;
	if ((size_t)linear + length > (size_t)DOS_ADDRESS_SPACE)
	{
		length = (size_t)((uint32_t)DOS_ADDRESS_SPACE - linear);
	}
	if (dos_machine_read_memory(a->machine, linear, dd_slice_u8_make(bytes, length)) != DD_OK)
	{
		length = 0;
	}
	for (i = 0; i < length; ++i)
	{
		if (i > 0)
		{
			hex[at++] = ' ';
		}
		hex[at++] = digits[bytes[i] >> 4];
		hex[at++] = digits[bytes[i] & 15];
		ascii[i] = (char)(bytes[i] >= 32 && bytes[i] < 127 ? bytes[i] : '.');
	}
	ascii[length] = 0;
	txt_json_writer_key(json, cstr("memory"));
	txt_json_writer_object(json);
	txt_json_writer_member_integer(json, cstr("segment"), segment);
	txt_json_writer_member_integer(json, cstr("offset"), offset);
	txt_json_writer_member_integer(json, cstr("linear"), linear);
	txt_json_writer_member_integer(json, cstr("length"), (int64_t)length);
	txt_json_writer_member_text(json, cstr("hex"), dd_string_make((const uint8_t*)hex, at));
	txt_json_writer_member_text(json, cstr("ascii"), dd_string_make((const uint8_t*)ascii, length));
	txt_json_writer_end_object(json);
	(void)snprintf(line, sizeof line, "\nMemory %04" PRIX32 ":%04" PRIX32 " (%zu bytes): ", segment, offset, length);
	ui_agent_result_say(r, cstr(line));
	ui_agent_result_say(r, dd_string_make((const uint8_t*)hex, at));
}

static void register_member(txt_json_writer* json, const char* name, uint16_t value)
{
	txt_json_writer_member_integer(json, cstr(name), value);
}

static void run_debug(void* ctx, ui_agent_call* call)
{
	dui_app* a = dui_app_get();
	ui_agent_result* r = ui_agent_call_result(call);
	const dd_error* error;
	txt_json_writer* json;
	dos_debug_state state;
	char formatted[DOS_DEBUG_TEXT_SIZE];
	char mode[16];
	size_t length = 0;
	size_t i;
	(void)ctx;
	if (a->machine == NULL)
	{
		fail(call, "The emulator is not running.");
		return;
	}
	memset(&state, 0, sizeof state);
	dos_debug_capture(a->machine, &state);
	if (dos_debug_format(&state, dd_slice_u8_make((uint8_t*)formatted, sizeof formatted), &length) != DD_OK)
	{
		length = 0;
	}
	ui_agent_result_say(r, dd_string_make((const uint8_t*)formatted, length));
	error = dos_machine_error(a->machine);
	json = ui_agent_result_json(r);
	txt_json_writer_object(json);
	txt_json_writer_key(json, cstr("registers"));
	txt_json_writer_object(json);
	register_member(json, "ax", state.ax);
	register_member(json, "bx", state.bx);
	register_member(json, "cx", state.cx);
	register_member(json, "dx", state.dx);
	register_member(json, "si", state.si);
	register_member(json, "di", state.di);
	register_member(json, "bp", state.bp);
	register_member(json, "sp", state.sp);
	register_member(json, "cs", state.cs);
	register_member(json, "ds", state.ds);
	register_member(json, "es", state.es);
	register_member(json, "ss", state.ss);
	register_member(json, "ip", state.ip);
	register_member(json, "flags", state.flags);
	txt_json_writer_end_object(json);
	txt_json_writer_member_integer(json, cstr("cycles"), (int64_t)state.cycles);
	(void)snprintf(mode, sizeof mode, "%02" PRIX32 "h", (uint32_t)state.video_mode);
	txt_json_writer_member_text(json, cstr("video_mode"), cstr(mode));
	txt_json_writer_member_integer(json, cstr("psp_segment"), state.psp_segment);
	txt_json_writer_member_integer(json, cstr("dta"), state.dta);
	txt_json_writer_member_integer(json, cstr("free_paragraphs"), state.free_paragraphs);
	txt_json_writer_member_integer(json, cstr("largest_block"), state.largest_block);
	txt_json_writer_member_integer(json, cstr("open_files"), state.open_files);
	txt_json_writer_member_integer(json, cstr("timer_ticks"), state.timer_ticks);
	txt_json_writer_member_boolean(json, cstr("adlib_active"), state.adlib_active);
	txt_json_writer_member_boolean(json, cstr("faulted"), dos_machine_faulted(a->machine));
	if (error->text[0] != 0)
	{
		txt_json_writer_member_text(json, cstr("error"), cstr(error->text));
	}
	txt_json_writer_key(json, cstr("disassembly"));
	txt_json_writer_array(json);
	for (i = 0; i < (size_t)DOS_DEBUG_CODE_LINES; ++i)
	{
		if (state.code[i].text[0] == 0)
		{
			continue;
		}
		txt_json_writer_object(json);
		txt_json_writer_member_text(json, cstr("bytes"), cstr(state.code[i].bytes));
		txt_json_writer_member_text(json, cstr("text"), cstr(state.code[i].text));
		txt_json_writer_end_object(json);
	}
	txt_json_writer_end_array(json);
	if (ui_agent_arg_has(call, cstr("segment")) || ui_agent_arg_has(call, cstr("offset")))
	{
		dump_memory(a, call, &state, json, r);
	}
	txt_json_writer_end_object(json);
}

/* ---- The hooks ---------------------------------------------------------------------------------------------------- */

/* status says what the window shows, the text screen among it. */
static void status_heard(void* ctx, ui_agent_out* out)
{
	(void)ctx;
	add(out->text, "; ");
	write_view(dui_app_get(), out->json, out->text, true);
}

/* What act and press answer with. */
static void view_heard(void* ctx, ui_agent_out* out, size_t listed)
{
	(void)ctx;
	write_view(dui_app_get(), out->json, out->text, listed > 0);
}

/* Keys and mouse events queued are still to reach the machine: wait_until_idle waits them out. */
static void busy_heard(void* ctx, ui_agent_list* out)
{
	const dui_app* a = dui_app_get();
	(void)ctx;
	if (a->key_count != 0)
	{
		ui_agent_list_add(out, cstr("typing keys"));
	}
	if (a->mouse_count != 0)
	{
		ui_agent_list_add(out, cstr("moving the mouse"));
	}
}

static void facts_heard(void* ctx, ui_agent_list* out)
{
	const dui_app* a = dui_app_get();
	(void)ctx;
	ui_agent_list_add(out, cstr("machine"));
	ui_agent_list_add(out, cstr("80386, DOS 5.0"));
	ui_agent_list_add(out, cstr("drive"));
	ui_agent_list_add(out, a->host != NULL ? dos_folder_host_root(a->host) : none());
	ui_agent_list_add(out, cstr("sound"));
	ui_agent_list_add(out, cstr(!a->sound_on ? "off" : a->audio_open ? "on" : "on, with no audio device"));
	ui_agent_list_add(out, cstr("window"));
	ui_agent_list_add(out, cstr(a->offscreen ? "out of sight" : "on the desktop"));
}

static void counter(ui_agent_out* out, const char* name, uint64_t value)
{
	txt_json_writer_member_integer(out->json, cstr(name), value <= (uint64_t)INT64_MAX ? (int64_t)value : INT64_MAX);
	add(out->text, name);
	add(out->text, ": ");
	ld_string_buf_add_u64(out->text, value);
	add(out->text, "\n");
}

static void counters_heard(void* ctx, ui_agent_out* out)
{
	const dui_app* a = dui_app_get();
	const dui_heap_usage heap = dui_heap_usage_now();
	(void)ctx;
	counter(out, "frames", a->frames);
	counter(out, "cycles", a->machine != NULL ? dos_machine_cycles(a->machine) : 0u);
	counter(out, "instructions", a->machine != NULL ? dos_machine_instructions(a->machine) : 0u);
	counter(out, "keys_queued", (uint64_t)a->key_count);
	counter(out, "heap_live_bytes", heap.live_bytes);
	counter(out, "heap_live_blocks", heap.live_blocks);
	counter(out, "heap_peak_bytes", heap.peak_bytes);
	counter(out, "heap_refused", heap.refused);
}

/* ---- The tables --------------------------------------------------------------------------------------------------- */

static const ui_agent_tool dui_tools[] = {
	{.name = DD_STR("dos_open"),
     .title = DD_STR("Open a DOS program or folder"),
     .description = {(const uint8_t*)open_description, sizeof open_description - 1},
     .input_schema = {(const uint8_t*)open_schema, sizeof open_schema - 1},
     .tier = UI_AGENT_TIER_WRITE,
     .flags = UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_open},
	{.name = DD_STR("dos_type"),
     .title = DD_STR("Type text or keys into DOS"),
     .description = {(const uint8_t*)type_description, sizeof type_description - 1},
     .input_schema = {(const uint8_t*)type_schema, sizeof type_schema - 1},
     .tier = UI_AGENT_TIER_WRITE,
     .flags = UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_type},
	{.name = DD_STR("dos_wait"),
     .title = DD_STR("Wait for DOS screen or state"),
     .description = {(const uint8_t*)wait_description, sizeof wait_description - 1},
     .input_schema = {(const uint8_t*)wait_schema, sizeof wait_schema - 1},
     .tier = UI_AGENT_TIER_READ,
     .flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_wait},
	{.name = DD_STR("dos_mouse"),
     .title = DD_STR("Control the DOS mouse"),
     .description = {(const uint8_t*)mouse_description, sizeof mouse_description - 1},
     .input_schema = {(const uint8_t*)mouse_schema, sizeof mouse_schema - 1},
     .tier = UI_AGENT_TIER_WRITE,
     .flags = UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_mouse},
	{.name = DD_STR("dos_step"),
     .title = DD_STR("Step DOS frames"),
     .description = {(const uint8_t*)step_description, sizeof step_description - 1},
     .input_schema = {(const uint8_t*)step_schema, sizeof step_schema - 1},
     .tier = UI_AGENT_TIER_WRITE,
     .flags = UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_step},
	{.name = DD_STR("dos_debug"),
     .title = DD_STR("Inspect DOS CPU, state and memory"),
     .description = {(const uint8_t*)debug_description, sizeof debug_description - 1},
     .input_schema = {(const uint8_t*)debug_schema, sizeof debug_schema - 1},
     .tier = UI_AGENT_TIER_READ,
     .flags = UI_AGENT_TOOL_READ_ONLY | UI_AGENT_TOOL_IDEMPOTENT | UI_AGENT_TOOL_NEEDS_WINDOW,
     .run = run_debug},
};

static const ui_agent_topic dui_topics[] = {
	{.name = DD_STR("overview"), .text = {(const uint8_t*)overview_topic, sizeof overview_topic - 1}},
	{.name = DD_STR("keys"), .text = {(const uint8_t*)keys_topic, sizeof keys_topic - 1}},
};

static const ui_agent_app dui_agent = {
	.name = DD_STR("dui"),
	.version = DD_STR("2.0.0"),
	.instructions = {(const uint8_t*)dui_instructions, sizeof dui_instructions - 1},
	.topics = dui_topics,
	.topic_count = sizeof dui_topics / sizeof dui_topics[0],
	.tools = dui_tools,
	.tool_count = sizeof dui_tools / sizeof dui_tools[0],
	.busy = busy_heard,
	.status = status_heard,
	.view = view_heard,
	.facts = facts_heard,
	.counters = counters_heard,
};

const ui_agent_app* dui_agent_tables(void)
{
	return &dui_agent;
}
