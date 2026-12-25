/* libdos by Zac Walker
 *
 * dui, the windowed app: what its parts share. app.c is the application - its state, its window and views, its
 * commands and menus, the machine it runs, the sound it plays and the files it opens; agent.c is what it adds to an
 * agent's session; keys.c the window's keys and typed characters as the machine's; heap.c its allocator; main.c its
 * entry. The tests (tests/dui_tests.c) drive app.c and agent.c through what is declared here, the state included. */

#ifndef DUI_H
#define DUI_H

#include "dd.h"
#include "libdesktop/draw/textures.h"
#include "libdesktop/platform.h"
#include "libdesktop/ui.h"
#include "libdos/folder-host.h"
#include "libdos/machine.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum
{
	/* The main window's key, the only window dui opens. */
	DUI_WINDOW = 1,
	/* The frames a second the machine runs by the wall clock. */
	DUI_FRAMES_PER_SECOND = 60,
	/* The steps a second while the sound paces the frames: each runs a frame when the stream has room for its sound. */
	DUI_PACED_STEPS = 240,
	/* One frame's sound, and the blocks of it the stream holds. */
	DUI_SAMPLES_PER_FRAME = DOS_SAMPLE_RATE / DUI_FRAMES_PER_SECOND,
	DUI_AUDIO_BLOCKS = 4,
	/* The frames -test runs before it looks at what the window shows. */
	DUI_CHECK_FRAMES = 120,
	/* The frames between the title's catching up with the program and the mode. */
	DUI_TITLE_FRAMES = 30,
	/* The scratch a machine keeps in its block; past it, the machine grows through dui's allocator. */
	DUI_MACHINE_SCRATCH = 65536,
	/* The largest program image dui reads to run from outside the drive. */
	DUI_PROGRAM_MAX = 0x100000,
	/* The longest host path dui builds, its NUL included. */
	DUI_PATH_MAX = 4096,
	/* The text screen's bytes at the most, its zero byte included. */
	DUI_SCREEN_SIZE = 8192,
	/* The keys and mouse events an agent's tools queue, at the most, and the waits on the screen they may hold. */
	DUI_KEY_QUEUE = 4096,
	DUI_MOUSE_QUEUE = 64,
	DUI_WAITS = 16,
	DUI_WAIT_TEXT = 256,
	/* A message's bytes, and the title's. */
	DUI_MESSAGE_TEXT = 512,
	DUI_TITLE_TEXT = 256
};

/* The controls each view names. */
enum
{
	DUI_ID_MENU_BAR = 1,
	DUI_ID_SCREEN = 1,
	DUI_ID_MESSAGE_TEXT = 1,
	DUI_ID_MESSAGE_OK = 2
};

/* The commands of dui's table, by id: the menus', the keys' and the agent's. */
enum
{
	DUI_CMD_OPEN_PROGRAM = 1,
	DUI_CMD_OPEN_FOLDER,
	DUI_CMD_EXIT,
	DUI_CMD_RESET,
	DUI_CMD_PAUSE,
	DUI_CMD_SOUND,
	DUI_CMD_ABOUT
};

enum
{
	DUI_COMMAND_COUNT = 7
};

/* ---- The views -------------------------------------------------------------------------------------------------- */

/* The menu bar, in the top slot; the system's own menu bar shows the same menus where there is one. */
typedef struct dui_menu_view
{
	ui_view view;
	ui_menu_bar_state bar;
} dui_menu_view;

/* The screen, in the rest of the window: a canvas that paints the machine's picture and gives the machine every key, the
   text an agent types and the pointer. */
typedef struct dui_screen_view
{
	ui_view view;
	ui_canvas_state screen;
} dui_screen_view;

/* The one dialog dui shows: an error it reports, or About. */
typedef struct dui_message_view
{
	ui_view view;
	ui_label_state text;
	char text_buf[DUI_MESSAGE_TEXT];
	ui_button_state ok;
} dui_message_view;

/* ---- The picture -------------------------------------------------------------------------------------------------- */

/* Where the machine's picture lies on the screen: scaled by a whole number on each axis, at least square and at most
   twice as tall as wide, and centred - cropped to its middle where the screen is smaller than the mode. */
typedef struct dui_layout
{
	int32_t x; /* its top-left corner in the screen's pixels: negative where it is cropped */
	int32_t y;
	int32_t scale_x;
	int32_t scale_y;
	int32_t width; /* the mode's pixels */
	int32_t height;
} dui_layout;

/* The layout of a mode of width by height pixels on a screen of screen_width by screen_height pixels; its scales are 1
   where either is empty. */
dui_layout dui_layout_for(int32_t screen_width, int32_t screen_height, int32_t width, int32_t height);

/* ---- What an agent's tools queue --------------------------------------------------------------------------------- */

/* A key for the machine, paced a frame at a time so neither the keyboard controller's queue nor the BIOS's buffer
   overflows. */
typedef struct dui_queued_key
{
	uint8_t key;  /* a dos_machine_key */
	uint8_t down; /* 1 pressed, 0 let go */
	uint8_t step; /* 1: the frame ends after it */
	uint8_t reserved;
} dui_queued_key;

/* The mouse driver's buttons, in its order, and none. */
typedef enum dui_button
{
	DUI_BUTTON_LEFT,
	DUI_BUTTON_RIGHT,
	DUI_BUTTON_MIDDLE,
	DUI_BUTTON_NONE
} dui_button;

/* A move or a button of the mouse, after frames_wait frames. */
typedef struct dui_queued_mouse
{
	int32_t x; /* in the picture's pixels, where moves is set */
	int32_t y;
	uint8_t moves;  /* the mouse moves to x, y first */
	uint8_t button; /* the dui_button pressed or let go: DUI_BUTTON_NONE for a move alone */
	uint8_t down;
	uint8_t frames_wait;
} dui_queued_mouse;

/* What a call waiting on the machine waits for: text on the text screen, text gone from it, the prompt, a frame. The
   call holds a key to it, its index and generation, never its address. */
typedef struct dui_wait
{
	bool used;
	bool prompt;
	bool has_frame;
	bool ended;          /* a reset or a mount came while it waited: it answers at once, unmatched */
	uint32_t generation; /* rises each time the record is taken, leaving the keys of earlier calls stale */
	uint64_t frame;
	uint64_t expires_ns; /* past it a record whose call was cancelled is taken again */
	char text[DUI_WAIT_TEXT];
	char gone[DUI_WAIT_TEXT];
} dui_wait;

/* What holds a machine key down. */
enum
{
	DUI_HELD_NONE = 0,
	DUI_HELD_BY_KEY,  /* a key of the window's, which dui_app.key_vk names: let go when the window no longer holds it */
	DUI_HELD_BY_AGENT /* an agent's queued key */
};

/* ---- The state ---------------------------------------------------------------------------------------------------- */

/* dui's state: one struct, static in app.c, never allocated. A run begins it at start and ends it at stop; headless is
   the caller's, kept across runs. */
typedef struct dui_app
{
	/* How it runs */
	bool headless;   /* the tests' and -test's: the window out of sight, silent, no message dialogs */
	bool self_check; /* -test: the run looks at its picture after DUI_CHECK_FRAMES frames and ends */
	bool agent;      /* an agent's session asked for the run */
	bool offscreen;  /* the window is out of sight: an agent's or a test's */
	bool global_menu;
	bool sound_on;   /* Machine > Sound */
	bool paused;     /* Machine > Pause */
	bool audio_open; /* the stream is open, and paces the frames */
	const dd_allocator* alloc;

	/* The machine and its drive */
	dos_machine* machine;
	dos_folder_host* host;
	pf_audio_stream audio;
	uint64_t frames; /* frames run since the run began: what dos_wait and dos_step count */
	uint32_t title_frames;

	/* The keyboard: what holds each machine key, and the window's key that does */
	uint8_t held[DOS_MACHINE_KEY_COUNT];
	uint16_t key_vk[DOS_MACHINE_KEY_COUNT];
	uint8_t agent_mods; /* the modifiers an agent's key pressed for itself, which its release lets go: UI_MOD_* >> 8 */

	/* What an agent's tools queued, as rings */
	dui_queued_key keys[DUI_KEY_QUEUE];
	size_t key_head;
	size_t key_count;
	dui_queued_mouse mice[DUI_MOUSE_QUEUE];
	size_t mouse_head;
	size_t mouse_count;
	dui_wait waits[DUI_WAITS];

	/* The picture: the texture that holds the machine's last frame (pictures, below), and where it was last painted */
	draw_texture_ref texture;
	int32_t picture_width;
	int32_t picture_height;
	ld_rect painted; /* the screen's pixels in its layer */
	float scale;     /* the screen's pixels per dip */
	dui_layout layout;

	/* The views, the command states and the words */
	dui_menu_view menu;
	dui_screen_view screen;
	dui_message_view message;
	uint8_t command_states[DUI_COMMAND_COUNT];
	char title[DUI_TITLE_TEXT];
	char last_message[DUI_MESSAGE_TEXT];
	char path[DUI_PATH_MAX];
	char place[DUI_PATH_MAX];
	uint8_t screen_text[DUI_SCREEN_SIZE];
	int16_t samples[DUI_SAMPLES_PER_FRAME];
	/* The machine's frames, in turn: the texture holds one, unchanged, while the next is copied into the other and
	   replaces it. */
	uint32_t shown;
	uint32_t pictures[2][DOS_PICTURE_MAX_WIDTH * DOS_PICTURE_MAX_HEIGHT];
} dui_app;

/* The state. */
dui_app* dui_app_get(void);
/* The frame the screen's texture holds, picture_width by picture_height words of 0x00RRGGBB. */
const uint32_t* dui_picture(const dui_app* a);

/* ---- The run ------------------------------------------------------------------------------------------------------ */

/* The run's configuration: dui's name, alloc - which must outlive the run and be safe from any thread - its tables and
   the agent's, and the command line, program first; empty: the process's own. headless opens the window out of sight,
   silent, with no message dialogs and no files - the log in memory alone - as -test and the tests run it. */
pf_config dui_config(const dd_allocator* alloc, dd_view_string args, bool headless);

/* The application's start, step and stop, over the state. */
pf_app dui_callbacks(void);

/* ---- What a menu, a drop, the command line and an agent's tools do ------------------------------------------------ */

/* Each answers why it could not, as words a person reads, or null where it did. */

/* Mounts a folder as drive C: and brings the prompt up in it. */
const char* dui_mount(dui_app* a, dd_string folder);
/* A folder, mounted; or a .exe or .com, run from its folder as drive C: - the current folder where it names none -
   with args as its command line. Anything else is refused before the drive is touched. */
const char* dui_open_path(dui_app* a, dd_string path, dd_string args);
/* Mounts folder as drive C: and runs the program at path from its bytes, so that a program kept outside the drive can
   work on it. */
const char* dui_open_program_in(dui_app* a, dd_string folder, dd_string path, dd_string args);

/* Back to the prompt the user sees and types at, as opening a folder does. */
void dui_reset(dui_app* a);
void dui_set_paused(dui_app* a, bool paused);
void dui_set_sound(dui_app* a, bool on);

/* Runs one frame of the machine: the queued keys and mouse events due, the machine's cycles, and with sound, its sound
   to the stream. */
void dui_run_frame(dui_app* a, bool sound);
/* The machine's last frame to the screen, where it changed, and the title to what runs. */
void dui_show_frame(dui_app* a);
void dui_update_title(dui_app* a);

/* The text screen, a line a row, in the state's storage, valid until the next call; empty in a graphics mode. */
dd_string dui_screen_text(dui_app* a);
/* What runs, as the title says it: the program's name, valid until the next call on the machine, or the prompt. */
dd_string dui_running(const dos_machine* m);

/* Lets the machine go of every key the window or an agent holds, and empties what the agent's tools queued. */
void dui_clear_queues(dui_app* a);
/* The entries dui_queue_chord queues for a chord held for hold_frames frames. */
size_t dui_chord_entries(bool ctrl, bool shift, bool alt, uint32_t hold_frames);
/* Queues a key's press and release with the modifiers held round it, as a person types a chord, the key held down for
   hold_frames frames more than the one it is pressed in; false, with nothing queued, where the queue has no room. */
bool dui_queue_chord(dui_app* a, dos_machine_key key, bool ctrl, bool shift, bool alt, uint32_t hold_frames);
/* Queues a mouse event; false where the queue has no room. */
bool dui_queue_mouse(dui_app* a, dui_queued_mouse event);
/* The queue's room, in entries. */
size_t dui_key_room(const dui_app* a);
bool dui_queues_empty(const dui_app* a);

/* An error, or what went wrong, said in the log and - but for a headless run or an agent's - in a dialog over the
   window. */
void dui_report(dui_app* a, const char* message);

/* ---- The keys: keys.c --------------------------------------------------------------------------------------------- */

/* The machine's key for a window's key - a UI_KEY_* code or a letter's or digit's upper-case ASCII - or DOS_KEY_NONE
   for one the machine has not got. Shift, Ctrl and Alt are the machine's left ones. */
dos_machine_key dui_key_of(uint16_t key);
bool dui_key_is_modifier(dos_machine_key key);
/* The machine's key that types c on a US keyboard, and whether Shift is held for it; false for a character no key
   types. Backspace is '\b'. */
bool dui_character_key(uint32_t c, dos_machine_key* key, bool* shift);

/* ---- The allocator: heap.c ---------------------------------------------------------------------------------------- */

/* The C runtime's malloc and free as dui's allocator, safe from any thread; static. */
const dd_allocator* dui_heap(void);

/* What it has given out and not taken back. */
typedef struct dui_heap_usage
{
	uint64_t live_bytes;
	uint64_t live_blocks;
	uint64_t peak_bytes;
	uint64_t refused;
} dui_heap_usage;

dui_heap_usage dui_heap_usage_now(void);

/* ---- The agent: agent.c ------------------------------------------------------------------------------------------- */

/* What dui tells an agent's session: its name, guidance, help topics, its tools and its hooks. Static. */
const ui_agent_app* dui_agent_tables(void);

/* A wait record, cleared, for a call's wait of timeout_ms from now_ns; null where every one is held. A call the client
   cancelled is never answered, so a record is taken again five seconds after its wait would have run out. */
dui_wait* dui_take_wait(dui_app* a, uint64_t now_ns, uint32_t timeout_ms);
/* What a waiting call holds in place of its record: the record's index and generation, in one number. */
uintptr_t dui_wait_key(const dui_app* a, const dui_wait* w);
/* The record a key names; null where the key is stale, its record let go or taken again since. */
dui_wait* dui_wait_of(dui_app* a, uintptr_t key);
/* Ends every call waiting on the machine: a reset or a mount starts another session, whose screen and prompt are not
   what the calls waited for, so each answers at once that its condition was not met. */
void dui_end_waits(dui_app* a);
/* Whether a wait's condition holds now. An ended wait's never does. */
bool dui_wait_matched(dui_app* a, const dui_wait* w);

#endif
