// libdos by Zac Walker
//
// The built-in command interpreter. It writes to the emulated text screen and
// reads the emulated keyboard buffer, so it looks and behaves like a program
// running on the machine, and it reaches the drive through the same host
// services INT 21h uses - what DIR lists is what a program will find.

#include "shell.h"

#include "command.h"
#include "host-calls.h"
#include "machine-state.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	SHELL_PATH = 128, // a DOS path: 127 bytes and a NUL
	SHELL_LINE = 128, // a command tail: 127 bytes and a NUL
	SHELL_WORD = 64   // a command word: 63 bytes and a NUL
};

// A DOS path in fixed storage, with its length.
typedef struct path_buf
{
	uint8_t text[SHELL_PATH];
	size_t len;
} path_buf;

static const uint8_t shell_attribute = 0x07;

static uint8_t upper(uint8_t c)
{
	return c >= 'a' && c <= 'z' ? (uint8_t)(c - 32) : c;
}

static bool equals(dd_string text, const char* word)
{
	const size_t n = strlen(word);
	if (text.len != n)
	{
		return false;
	}
	for (size_t i = 0; i < n; ++i)
	{
		if (upper(text.p[i]) != upper((uint8_t)word[i]))
		{
			return false;
		}
	}
	return true;
}

// The text a NUL-terminated char array holds, at most `size` bytes of it.
static dd_string stored_text(dd_view_u8 storage)
{
	size_t n = 0;
	while (n < storage.len && storage.p[n] != 0)
	{
		++n;
	}
	return dos_string_make(storage.p, n);
}

static dd_string from_index(dd_string text, size_t at)
{
	return dos_string_sub(text, at, text.len - at);
}

// The index of the last byte that is c; the length of text if there is none.
static size_t last_of(dd_string text, uint8_t c)
{
	for (size_t i = text.len; i-- > 0;)
	{
		if (text.p[i] == c)
		{
			return i;
		}
	}
	return text.len;
}

static void write_text(dos_machine* s, dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\n')
		{
			dos_vga_write_char(s, 0, '\r', shell_attribute, true);
		}
		dos_vga_write_char(s, 0, text.p[i], shell_attribute, true);
	}
}

static void write_line(dos_machine* s, dd_string text)
{
	write_text(s, text);
	write_text(s, (dd_string)DD_STR("\n"));
}

static void write_prompt(dos_machine* s)
{
	char prompt[80] = {0};
	const uint8_t drive = s->dos.current_drive;
	const char* cwd = s->dos.cwd[drive < 3 ? drive : 2];
	const dd_string dir = cwd[0] != 0 ? stored_text(dd_view_of(cwd, sizeof s->dos.cwd[0])) : (dd_string)DD_STR("\\");
	snprintf(prompt, sizeof prompt, "%c:%.*s>", (char)('A' + drive), (int)dir.len, (const char*)dir.p);
	write_text(s, stored_text(dd_view_of(prompt, sizeof prompt)));
}

static void screen_output(dos_machine* s, dd_string text, bool error, void* context)
{
	(void)error;
	(void)context;
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '\r')
		{
			continue; // the screen writer turns \n into a new line
		}
		if (text.p[i] == '\n')
		{
			dos_vga_write_char(s, 0, '\r', shell_attribute, true);
		}
		dos_vga_write_char(s, 0, text.p[i], shell_attribute, true);
	}
}

static void screen_clear(dos_machine* s, void* context)
{
	(void)context;
	dos_vga_set_mode(s, 3);
}

// The prompt cannot stop for an answer, so a question stays open: the
// next line typed answers it, and a yes runs the command again.
static bool screen_confirm(dos_machine* s, dd_string question, void* context)
{
	(void)context;
	if (s->shell.answered)
	{
		return true;
	}
	screen_output(s, question, false, NULL);
	s->shell.asking = true;
	return false;
}

// The built-in commands write to the screen here, rather than through a
// program's standard output as they do for COMMAND.COM /C.
static const dos_command_output screen = {screen_output, screen_clear, screen_confirm, NULL};

static void command_mem(dos_machine* s)
{
	uint16_t largest = 0;
	uint16_t free_paragraphs = 0;
	uint16_t mcb = s->dos.first_mcb;
	for (uint32_t guard = 0; guard < 256; ++guard)
	{
		const uint8_t type = dos_read8(s, mcb, 0);
		const uint16_t owner = dos_read16(s, mcb, 1);
		const uint16_t size = dos_read16(s, mcb, 3);
		if (owner == 0)
		{
			free_paragraphs = (uint16_t)(free_paragraphs + size);
			if (size > largest)
			{
				largest = size;
			}
		}
		if (type != 'M')
		{
			break;
		}
		mcb = (uint16_t)(mcb + size + 1);
	}
	char text[96] = {0};
	snprintf(text, sizeof text, "%6" PRIu32 " bytes total conventional memory", 640u * 1024);
	write_line(s, stored_text(dd_view_of(text, sizeof text)));
	snprintf(text, sizeof text, "%6" PRIu32 " bytes free, largest block %" PRIu32 " bytes",
	         (uint32_t)free_paragraphs * 16, (uint32_t)largest * 16);
	write_line(s, stored_text(dd_view_of(text, sizeof text)));
}

static void command_help(dos_machine* s)
{
	write_line(s, (dd_string)DD_STR(""));
	write_line(s, (dd_string)DD_STR("  DIR [path]     list a directory        CLS    clear the screen"));
	write_line(s, (dd_string)DD_STR("  CD [path]      change directory        VER    version"));
	write_line(s, (dd_string)DD_STR("  MD / RD path   make/remove directory   MEM    free memory"));
	write_line(s, (dd_string)DD_STR("  DEL file       delete a file           EXIT   quit"));
	write_line(s, (dd_string)DD_STR("  TYPE file      show a file             COPY / REN / ATTRIB / ECHO"));
	write_line(s, (dd_string)DD_STR(""));
	write_line(s, (dd_string)DD_STR("  Type the name of an .EXE or .COM file to run it."));
	write_line(s, (dd_string)DD_STR(""));
}

static dd_string path_text(const path_buf* path)
{
	return dos_string_make(path->text, path->len);
}

// The normalised DOS path input names, written into path.
static dd_string resolve(dos_machine* s, dd_string input, path_buf* path)
{
	path->len = dos_resolve_path(s, input, dos_slice_u8_make(path->text, sizeof path->text)).len;
	return path_text(path);
}

// Writes a, b and c one after another into path, cut to the DOS path limit. None of them may be a view of path.
static void path_build(path_buf* path, dd_string a, dd_string b, dd_string c)
{
	dos_string_buf text = dos_string_buf_make(dos_slice_u8_make(path->text, sizeof path->text));
	dos_string_buf_add(&text, a);
	dos_string_buf_add(&text, b);
	dos_string_buf_add(&text, c);
	path->len = text.len;
}

// Finds what the user meant: an explicit extension, or .COM then .EXE.
static dd_status resolve_program(dos_machine* s, dd_string name, path_buf* out, dos_file_info* info)
{
	if (!dos_host_present(&s->host))
	{
		return DD_NOT_FOUND;
	}

	const size_t dot = last_of(name, '.');
	if (dot != name.len)
	{
		const dd_string extension = from_index(name, dot);
		if (equals(extension, ".exe") || equals(extension, ".com"))
		{
			resolve(s, name, out);
			const dd_status status = s->host.file_info(s->host.ctx, path_text(out), info);
			return status == DD_OK && info->directory ? DD_IS_DIRECTORY : status;
		}
	}

	static const char* const extensions[] = {".COM", ".EXE"};
	for (size_t i = 0; i < sizeof extensions / sizeof extensions[0]; ++i)
	{
		path_buf with_extension;
		path_build(&with_extension, name, dd_string_cstr(extensions[i]), (dd_string)DD_STR(""));
		resolve(s, path_text(&with_extension), out);
		const dd_status status = s->host.file_info(s->host.ctx, path_text(out), info);
		if (status != DD_NOT_FOUND && (status != DD_OK || !info->directory))
		{
			return status;
		}
	}
	return DD_NOT_FOUND;
}

static void execute_line(dos_machine* s, dd_string line)
{
	uint8_t command_text[SHELL_WORD];
	dd_string argument;
	bool separated = true;
	const size_t length = dos_command_split(line, dos_slice_u8_make(command_text, sizeof command_text), &argument,
	                                        &separated);
	if (length == 0)
	{
		return;
	}
	const dd_string command = dos_string_make(command_text, length);

	uint8_t code = 0;
	if (equals(command, "mem"))
	{
		command_mem(s);
	}
	else if (equals(command, "help") || equals(command, "?"))
	{
		command_help(s);
	}
	else if (equals(command, "exit"))
	{
		s->shell.active = false;
		s->exited = true;
	}
	else if (!dos_command_builtin(s, command, argument, &screen, &code, separated) &&
	         dos_shell_run(s, command, argument) == DD_NOT_FOUND)
	{
		write_line(s, (dd_string)DD_STR("Bad command or file name"));
	}
}

dd_status dos_shell_run_image(dos_machine* s, dd_view_u8 image, dd_string dos_path, dd_string command_line)
{
	// Typed at the prompt, the path or command line may live inside `s`, which the reset below clears.
	path_buf saved_path;
	dos_string_buf saved = dos_string_buf_make(dos_slice_u8_make(saved_path.text, sizeof saved_path.text));
	dos_string_buf_add(&saved, dos_path);
	saved_path.len = saved.len;
	uint8_t tail_text[SHELL_LINE];
	dos_string_buf tail = dos_string_buf_make(dos_slice_u8_make(tail_text, sizeof tail_text));
	dos_string_buf_add(&tail, command_line);

	// The program gets a machine of its own; only the current directory and the shell's own state survive.
	const bool shell_was_active = s->shell.active;
	s->boot_mode = false;
	dos_machine_reset(s);
	s->shell.active = shell_was_active;

	const dd_string path = path_text(&saved_path);
	if (!dos_load_program(s, image, path, dos_string_buf_text(&tail), &s->error))
	{
		write_line(s, dd_string_cstr(s->error.text));
		return s->error.status;
	}

	size_t leaf = 0;
	for (size_t i = 0; i < path.len; ++i)
	{
		if (path.p[i] == '\\')
		{
			leaf = i + 1;
		}
	}
	snprintf(s->shell.program, sizeof s->shell.program, "%.*s", (int)(path.len - leaf), (const char*)(path.p + leaf));
	s->shell.program_running = true;
	s->exited = false;
	return DD_OK;
}

dd_status dos_shell_run(dos_machine* s, dd_string name, dd_string command_line)
{
	path_buf path;
	dos_file_info info = {0};
	dd_status status = resolve_program(s, name, &path, &info);

	dd_arena* a = dos_machine_scratch(s);
	const dd_arena_mark mark = dd_arena_save(a);
	dd_view_u8 image = {NULL, 0};
	if (status == DD_OK)
	{
		status = dos_read_program_bytes(&s->host, a, path_text(&path), info.size, &image);
	}
	if (status == DD_OK)
	{
		status = dos_shell_run_image(s, image, path_text(&path), command_line);
	}
	else if (status != DD_NOT_FOUND)
	{
		const dd_string reason = (dd_string)DD_STR("Cannot read that DOS program");
		(void)dd_fail(&s->error, status, reason);
		write_line(s, reason);
	}
	dd_arena_restore(a, mark);
	return status;
}

void dos_shell_start(dos_machine* s)
{
	s->shell.active = true;
	s->shell.program_running = false;
	s->shell.asking = false;
	s->shell.answered = false;
	s->shell.length = 0;
	s->shell.line[0] = 0;
	s->exited = false;

	dos_vga_set_mode(s, 3);
	write_line(s, (dd_string)DD_STR("libdos"));
	write_line(s, (dd_string)DD_STR(""));
	write_line(s, (dd_string)DD_STR("Type HELP for a list of commands, or the name of a program to run it."));
	write_line(s, (dd_string)DD_STR("You can also drop a program or a folder onto the window."));
	write_line(s, (dd_string)DD_STR(""));
	write_prompt(s);
}

void dos_shell_tick(dos_machine* s)
{
	dos_shell_state* shell = &s->shell;
	if (!shell->active || shell->program_running)
	{
		return;
	}

	uint16_t key = 0;
	while (dos_bios_pop_key(s, &key))
	{
		const uint8_t ch = (uint8_t)(key & 0xff);
		if (ch == 13)
		{
			write_text(s, (dd_string)DD_STR("\n"));
			const size_t typed = shell->length;
			shell->line[shell->length] = 0;
			shell->length = 0;
			if (shell->asking)
			{
				shell->asking = false;
				size_t at = 0;
				while (at < typed && shell->line[at] == ' ')
				{
					++at;
				}
				const uint8_t answer = at < typed ? (uint8_t)shell->line[at] : 0;
				if (upper(answer) == 'Y')
				{
					shell->answered = true;
					execute_line(s, stored_text(dd_view_of(shell->asked, sizeof shell->asked)));
					shell->answered = false;
				}
			}
			else
			{
				execute_line(s, stored_text(dd_view_of(shell->line, sizeof shell->line)));
				if (shell->asking)
				{
					const dd_string text = stored_text(dd_view_of(shell->line, sizeof shell->line));
					snprintf(shell->asked, sizeof shell->asked, "%.*s", (int)text.len, (const char*)text.p);
				}
			}
			if (shell->active && !shell->program_running && !shell->asking)
			{
				write_prompt(s);
			}
			shell->line[0] = 0;
		}
		else if (ch == 8)
		{
			if (shell->length > 0)
			{
				--shell->length;
				write_text(s, (dd_string)DD_STR("\b \b"));
			}
		}
		else if (ch >= 32 && ch < 127 && shell->length < sizeof shell->line - 1)
		{
			shell->line[shell->length++] = (char)ch;
			dos_vga_write_char(s, 0, ch, shell_attribute, true);
		}
	}
}

void dos_shell_program_finished(dos_machine* s)
{
	s->shell.program_running = false;
	s->shell.program[0] = 0;
	s->exited = false;
	s->shell.length = 0;

	// A program leaves the adapter in whatever mode it was using, and the
	// shell can only write to 80-column text on page 0. Anything else goes
	// back to mode 3; a text program's output stays where it can be read.
	dos_vga_state* v = &s->vga;
	if ((v->mode != 2 && v->mode != 3) || v->page != 0 || v->display_start != 0)
	{
		dos_vga_set_mode(s, 3);
	}
	else
	{
		v->cursor_visible = true;
		v->cursor_start = 6;
		v->cursor_end = 7;
		if (v->cursor_x[0] != 0)
		{
			write_text(s, (dd_string)DD_STR("\n"));
		}
	}

	if (s->faulted && s->error.text[0] != 0)
	{
		write_line(s, stored_text(dd_view_of(s->error.text, sizeof s->error.text)));
	}
	char text[80] = {0};
	snprintf(text, sizeof text, "Program ended with exit code %" PRIu8 ".", s->exit_code);
	write_line(s, stored_text(dd_view_of(text, sizeof text)));
	write_line(s, (dd_string)DD_STR(""));
	write_prompt(s);
}

void dos_shell_prompt(dos_machine* s)
{
	write_prompt(s);
}
