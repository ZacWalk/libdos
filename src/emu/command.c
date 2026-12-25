// libdos by Zac Walker
//
// The commands COMMAND.COM has built in, and COMMAND.COM /C itself. There is
// no COMMAND.COM in memory: a program that starts one to carry out a command
// line - NMAKE does, for every line that is not a plain program - has the line
// carried out here, and a program the line names is started as the caller's
// own child. File work goes through the same host services INT 21h uses.

#include "command.h"

#include "host-calls.h"
#include "machine-state.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

enum
{
	COMMAND_PATH = 128,  // a DOS path: dos_file.path holds 127 bytes and a NUL
	COMMAND_LINE = 128,  // a command line or tail: 127 bytes and a NUL
	COMMAND_WORD = 64,   // a command word: 63 bytes and a NUL
	COMMAND_NAME = 16,   // a program's base name for the host: 15 bytes and a NUL
	COMMAND_NESTING = 8, // nested IF, CALL or FOR commands under one COMMAND.COM /C
	COMMAND_COPY = 32768 // the buffer COPY joins files through
};

// The caller's table of output callbacks, and the machine they write for.
typedef struct printer
{
	dos_machine* s;
	const dos_command_output* out;
} printer;

// A DOS path in fixed storage, with its length.
typedef struct path_buf
{
	uint8_t text[COMMAND_PATH];
	size_t len;
} path_buf;

// A list of strings whose items live in a scratch arena.
typedef struct path_list
{
	dd_string* items;
	size_t len;
	size_t cap;
} path_list;

static uint8_t upper(uint8_t c)
{
	return c >= 'a' && c <= 'z' ? (uint8_t)(c - 32) : c;
}

static bool is_blank(uint8_t c)
{
	return c == ' ' || c == '\t';
}

static bool in_set(uint8_t c, const char* set)
{
	for (const char* p = set; *p != 0; ++p)
	{
		if ((uint8_t)*p == c)
		{
			return true;
		}
	}
	return false;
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

static bool equals_text(dd_string a, dd_string b)
{
	if (a.len != b.len)
	{
		return false;
	}
	for (size_t i = 0; i < a.len; ++i)
	{
		if (upper(a.p[i]) != upper(b.p[i]))
		{
			return false;
		}
	}
	return true;
}

// Whether text begins with word, and word is followed by the end of text or a blank.
static bool starts_with_word(dd_string text, const char* word)
{
	size_t i = 0;
	for (; word[i] != 0; ++i)
	{
		if (i >= text.len || upper(text.p[i]) != upper((uint8_t)word[i]))
		{
			return false;
		}
	}
	return i == text.len || is_blank(text.p[i]);
}

static dd_string from_index(dd_string text, size_t at)
{
	return dos_string_sub(text, at, text.len - at);
}

static dd_string skip_blanks(dd_string text)
{
	size_t i = 0;
	while (i < text.len && is_blank(text.p[i]))
	{
		++i;
	}
	return from_index(text, i);
}

// The text without its leading blanks or its trailing white space and control bytes.
static dd_string trimmed(dd_string text)
{
	dd_string out = skip_blanks(text);
	while (out.len != 0 && out.p[out.len - 1] <= ' ')
	{
		--out.len;
	}
	return out;
}

// The index of the first byte at or after `from` that is c; the length of text if there is none.
static size_t find_from(dd_string text, size_t from, uint8_t c)
{
	size_t i = from;
	while (i < text.len && text.p[i] != c)
	{
		++i;
	}
	return i;
}

// The index of the first blank at or after `from`; the length of text if there is none.
static size_t find_blank(dd_string text, size_t from)
{
	size_t i = from;
	while (i < text.len && !is_blank(text.p[i]))
	{
		++i;
	}
	return i;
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

static bool has_any(dd_string text, const char* set)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (in_set(text.p[i], set))
		{
			return true;
		}
	}
	return false;
}

// The leaf of a path: the text after its last backslash, slash or colon.
static dd_string name_of(dd_string path)
{
	size_t start = 0;
	for (size_t i = 0; i < path.len; ++i)
	{
		if (path.p[i] == '\\' || path.p[i] == '/' || path.p[i] == ':')
		{
			start = i + 1;
		}
	}
	return from_index(path, start);
}

// The directory part of a path, with its trailing backslash.
static dd_string directory_of(dd_string path)
{
	return dos_string_sub(path, 0, path.len - name_of(path).len);
}

// The next word of rest, split at blanks outside quotes, with its quotes. rest moves past it; false at its end.
static bool next_word(dd_string* rest, dd_string* word)
{
	const dd_string text = skip_blanks(*rest);
	*rest = text;
	if (text.len == 0)
	{
		return false;
	}
	size_t end = 0;
	bool quoted = false;
	while (end < text.len && (quoted || !is_blank(text.p[end])))
	{
		if (text.p[end] == '"')
		{
			quoted = !quoted;
		}
		++end;
	}
	*word = dos_string_sub(text, 0, end);
	*rest = from_index(text, end);
	return true;
}

// The number at the start of text, read as atoi reads it: white space, a sign, then digits. Saturates at int32_t's
// range.
static int32_t parse_level(dd_string text)
{
	size_t i = 0;
	bool negative = false;
	int64_t value = 0;
	while (i < text.len && (text.p[i] == ' ' || (text.p[i] >= '\t' && text.p[i] <= '\r')))
	{
		++i;
	}
	if (i < text.len && (text.p[i] == '+' || text.p[i] == '-'))
	{
		negative = text.p[i] == '-';
		++i;
	}
	for (; i < text.len && text.p[i] >= '0' && text.p[i] <= '9'; ++i)
	{
		if (value <= INT32_MAX)
		{
			value = value * 10 + (text.p[i] - '0');
		}
	}
	if (negative)
	{
		value = -value;
	}
	if (value > INT32_MAX)
	{
		return INT32_MAX;
	}
	if (value < INT32_MIN)
	{
		return INT32_MIN;
	}
	return (int32_t)value;
}

static bool is_batch(dd_string path)
{
	return path.len >= 4 && equals(from_index(path, path.len - 4), ".bat");
}

// Whether a part of a file name matches the way *.* and ????????.??? do: a '*' comes before any other character, or
// the part is all '?' and at least width long.
static bool names_part(dd_string part, size_t width)
{
	for (size_t i = 0; i < part.len; ++i)
	{
		if (part.p[i] == '*')
		{
			return true;
		}
		if (part.p[i] != '?')
		{
			return false;
		}
	}
	return part.len >= width;
}

// Whether a file name matches every file, as *.* and ????????.??? do.
static bool names_everything(dd_string name)
{
	const size_t dot = find_from(name, 0, '.');
	if (dot == name.len)
	{
		return false;
	}
	return names_part(dos_string_sub(name, 0, dot), 8) && names_part(from_index(name, dot + 1), 3);
}

// Appends item to list, growing the array in the arena. A refused allocation leaves the arena failed.
static void list_push(dd_arena* a, path_list* list, dd_string item)
{
	if (list->len == list->cap)
	{
		const size_t cap = list->cap != 0 ? list->cap * 2 : 16;
		size_t old_size = 0;
		size_t new_size = 0;
		if (!dd_mul_size(list->cap, sizeof(dd_string), &old_size) || !dd_mul_size(cap, sizeof(dd_string), &new_size))
		{
			a->failed = true;
			return;
		}
		dd_string* grown = (dd_string*)dd_arena_grow(a, list->items, old_size, new_size, _Alignof(dd_string));
		if (grown == NULL)
		{
			return;
		}
		list->items = grown;
		list->cap = cap;
	}
	list->items[list->len++] = item;
}

static void list_push_copy(dd_arena* a, path_list* list, dd_string text)
{
	const dd_string copy = dd_arena_string(a, text);
	if (copy.p != NULL)
	{
		list_push(a, list, copy);
	}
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

// Writes name into directory, with a backslash between them unless directory ends with one.
static void path_in_directory(path_buf* path, dd_string directory, dd_string name)
{
	const bool slash = directory.len != 0 && directory.p[directory.len - 1] == '\\';
	path_build(path, directory, slash ? (dd_string)DD_STR("") : (dd_string)DD_STR("\\"), name);
}

// The current directory of a drive, 0 for A:, as COMMAND.COM shows it: "C:\GAMES", or "C:\" at the root.
static dd_string current_directory(dos_machine* s, size_t drive, path_buf* path)
{
	const uint8_t letter = (uint8_t)('A' + drive);
	const dd_string dir = stored_text(dd_view_of(s->dos.cwd[drive < 3 ? drive : 2], sizeof s->dos.cwd[0]));
	path_build(path, dos_string_make(&letter, 1), (dd_string)DD_STR(":"), dir.len != 0 ? dir : (dd_string)DD_STR("\\"));
	return path_text(path);
}

static void print_raw(const printer* p, dd_string text, bool error)
{
	p->out->write(p->s, text, error, p->out->context);
}

static void print_text(const printer* p, dd_string text)
{
	print_raw(p, text, false);
}

static void print_line(const printer* p, dd_string text)
{
	print_raw(p, text, false);
	print_raw(p, (dd_string)DD_STR("\r\n"), false);
}

static void print_error(const printer* p, dd_string text)
{
	print_raw(p, text, true);
	print_raw(p, (dd_string)DD_STR("\r\n"), true);
}

static bool print_confirm(const printer* p, dd_string question)
{
	return p->out->confirm != NULL && p->out->confirm(p->s, question, p->out->context);
}

// Standard output, for a command line COMMAND.COM /C carries out.
static void handle_output(dos_machine* s, dd_string text, bool error, void* context)
{
	(void)context;
	size_t put = 0;
	// What a closed or failing standard output does not take is lost, as COMMAND.COM loses it.
	(void)dos_write_handle(s, (uint16_t)(error ? 2 : 1), dd_string_bytes(text), &put);
}

// Asks on standard output and takes a line from standard input as the answer, as COMMAND.COM does; with nothing there
// to read, it is no.
static bool handle_confirm(dos_machine* s, dd_string question, void* context)
{
	(void)context;
	handle_output(s, question, false, NULL);
	char answer = 0;
	for (uint32_t i = 0; i < 128; ++i)
	{
		uint8_t ch = 0;
		size_t got = 0;
		if (!dos_read_handle(s, 0, dos_slice_u8_make(&ch, 1), &got) || got != 1 || ch == '\n' || ch == 0x1a)
		{
			break;
		}
		if (answer == 0 && ch != ' ' && ch != '\t' && ch != '\r')
		{
			answer = (char)ch;
		}
	}
	handle_output(s, (dd_string)DD_STR("\r\n"), false, NULL);
	return answer == 'y' || answer == 'Y';
}

static void handle_clear(dos_machine* s, void* context)
{
	(void)context;
	const uint8_t file = dos_handle_file(s, 1);
	const bool screen = file != DOS_NO_FILE && s->dos.files[file].device == DOS_DEVICE_CON &&
	                    !dos_host_console_owned(&s->host);
	if (screen)
	{
		dos_vga_set_mode(s, 3);
	}
}

static void set_return_code(dos_machine* s, uint8_t code)
{
	s->dos.return_code = code;
	s->dos.return_type = 0;
}

static const char* const builtin_names[] = {
	"attrib", "break",  "cd",    "chdir", "cls",   "copy",  "ctty", "date",  "del",    "dir",
	"echo",   "erase",  "exit",  "goto",  "md",    "mkdir", "path", "pause", "rd",     "rem",
	"ren",    "rename", "rmdir", "set",   "shift", "time",  "type", "ver",   "verify", "vol",
};

static bool is_builtin(dd_string name)
{
	for (size_t i = 0; i < sizeof builtin_names / sizeof builtin_names[0]; ++i)
	{
		if (equals(name, builtin_names[i]))
		{
			return true;
		}
	}
	return false;
}

static bool is_directory(dos_machine* s, dd_string path)
{
	return dos_host_present(&s->host) && s->host.directory_exists(s->host.ctx, path);
}

static bool is_file(dos_machine* s, dd_string path)
{
	dos_file_info info = {0};
	return dos_host_present(&s->host) && s->host.file_info(s->host.ctx, path, &info) == DD_OK && !info.directory;
}

// Appends every file a pattern matches to out, as full DOS paths kept in the arena. `attributes` are the search's, as
// for AH=4Eh: 0 for the files DEL, COPY and FOR see, without the hidden and system ones ATTRIB also wants.
static void matches(dos_machine* s, dd_string pattern, uint8_t attributes, dd_arena* a, path_list* out)
{
	if (!dos_host_present(&s->host))
	{
		return;
	}
	dos_file_info info = {0};
	uint32_t search = 0;
	if (s->host.find_first(s->host.ctx, pattern, attributes, &search, &info) != DD_OK)
	{
		return;
	}
	const dd_string directory = directory_of(pattern);
	do
	{
		if (!info.directory)
		{
			path_buf full;
			path_build(&full, directory, stored_text(dd_view_of(info.name, sizeof info.name)), (dd_string)DD_STR(""));
			list_push_copy(a, out, path_text(&full));
		}
	} while (s->host.find_next(s->host.ctx, search, &info) == DD_OK);
	s->host.find_close(s->host.ctx, search);
}

// Appends `from` to an open file. In text mode a source ends at its first Ctrl+Z, as COPY /A reads it.
static bool append_file(dos_machine* s, dd_string from, uint32_t to, bool text, dd_slice_u8 buffer)
{
	uint32_t handle = 0;
	if (s->host.file_open(s->host.ctx, from, DOS_OPEN_READ, &handle) != DD_OK)
	{
		return false;
	}
	bool ok = true;
	for (;;)
	{
		size_t got = 0;
		if (s->host.file_read(s->host.ctx, handle, buffer, &got) != DD_OK || got == 0)
		{
			break;
		}
		bool end = false;
		if (text)
		{
			const void* marker = memchr(buffer.p, 0x1a, got);
			if (marker != NULL)
			{
				got = (size_t)((const uint8_t*)marker - buffer.p);
				end = true;
			}
		}
		size_t put = 0;
		if (got > 0 &&
		    (s->host.file_write(s->host.ctx, to, dos_view_u8_make(buffer.p, got), &put) != DD_OK || put != got))
		{
			ok = false;
			break;
		}
		if (end)
		{
			break;
		}
	}
	s->host.file_close(s->host.ctx, handle);
	return ok;
}

// Thousands separators, because a bare byte count of a game's data file is unreadable: into out, NUL-terminated and
// cut to fit.
static void format_size(uint32_t value, dd_slice_u8 out)
{
	char digits[16] = {0};
	const int length = snprintf(digits, sizeof digits, "%" PRIu32, value);
	dos_string_buf text = dos_string_buf_make(out);
	for (size_t i = 0; length > 0 && i < (size_t)length; ++i)
	{
		if (i > 0 && ((size_t)length - i) % 3 == 0)
		{
			dos_string_buf_add(&text, (dd_string)DD_STR(","));
		}
		dos_string_buf_add(&text, dos_string_make((const uint8_t*)&digits[i], 1));
	}
}

// COPY. A single file is copied as it is, keeping its date; several - joined with + or matched by a wildcard into one
// file - are joined, as text unless /B says otherwise, which is DOS's default for a join.
static uint8_t command_copy(dos_machine* s, dd_string argument, const printer* p)
{
	if (!dos_host_present(&s->host))
	{
		return 1;
	}
	bool binary = false;
	bool ascii = false;
	uint8_t joined_text[COMMAND_LINE];
	dos_string_buf joined = dos_string_buf_make(dos_slice_u8_make(joined_text, sizeof joined_text));
	dd_string rest = argument;
	dd_string word;
	while (next_word(&rest, &word))
	{
		uint8_t name_text[COMMAND_LINE];
		dos_string_buf name = dos_string_buf_make(dos_slice_u8_make(name_text, sizeof name_text));
		for (size_t i = 0; i < word.len; ++i)
		{
			if (word.p[i] == '/' && i + 1 < word.len)
			{
				++i;
				const uint8_t option = upper(word.p[i]);
				if (option == 'B')
				{
					binary = true;
				}
				if (option == 'A')
				{
					ascii = true;
				}
				continue;
			}
			if (word.p[i] != '"')
			{
				dos_string_buf_add(&name, dos_string_make(&word.p[i], 1));
			}
		}
		const dd_string leaf = dos_string_buf_text(&name);
		if (leaf.len == 0)
		{
			continue;
		}
		if (joined.len != 0 && joined.p[joined.len - 1] != '+' && leaf.p[0] != '+')
		{
			dos_string_buf_add(&joined, (dd_string)DD_STR(" "));
		}
		dos_string_buf_add(&joined, leaf);
	}

	dd_string parts[3];
	size_t part_count = 0;
	dd_string joined_rest = dos_string_buf_text(&joined);
	while (part_count < 3 && next_word(&joined_rest, &parts[part_count]))
	{
		++part_count;
	}
	if (part_count == 0 || part_count > 2)
	{
		print_error(p, part_count == 0 ? (dd_string)DD_STR("Required parameter missing")
		                               : (dd_string)DD_STR("Too many parameters"));
		return 1;
	}

	dd_arena* a = dos_machine_scratch(s);
	const dd_arena_mark mark = dd_arena_save(a);
	path_list sources = {NULL, 0, 0};
	const dd_string list = parts[0];
	size_t start = 0;
	for (;;)
	{
		const size_t plus = find_from(list, start, '+');
		const dd_string piece = dos_string_sub(list, start, plus - start);
		if (piece.len != 0)
		{
			path_buf path;
			resolve(s, piece, &path);
			if (has_any(path_text(&path), "*?"))
			{
				matches(s, path_text(&path), 0, a, &sources);
			}
			else
			{
				list_push_copy(a, &sources, path_text(&path));
			}
		}
		if (plus == list.len)
		{
			break;
		}
		start = plus + 1;
	}
	if (a->failed)
	{
		dd_arena_restore(a, mark);
		print_error(p, (dd_string)DD_STR("Insufficient memory"));
		return 1;
	}
	if (sources.len == 0)
	{
		dd_arena_restore(a, mark);
		print_error(p, (dd_string)DD_STR("File not found"));
		return 1;
	}

	path_buf destination;
	if (part_count == 2)
	{
		resolve(s, parts[1], &destination);
	}
	else
	{
		current_directory(s, s->dos.current_drive, &destination);
	}
	const bool into_directory = is_directory(s, path_text(&destination));
	const bool join = find_from(list, 0, '+') != list.len || (!into_directory && sources.len > 1);

	uint32_t copied = 0;
	if (join)
	{
		if (into_directory)
		{
			path_buf inside;
			path_in_directory(&inside, path_text(&destination), name_of(sources.items[0]));
			destination = inside;
		}
		// Creating the target empties it, so every source is checked first: a missing one must not cost an existing
		// target its contents, and a source that is the target must not be emptied before it is read.
		for (size_t i = 0; i < sources.len; ++i)
		{
			const char* failure = !is_file(s, sources.items[i]) ? "File not found"
			                      : equals_text(path_text(&destination), sources.items[i])
			                          ? "File cannot be copied onto itself"
			                          : NULL;
			if (failure != NULL)
			{
				dd_arena_restore(a, mark);
				print_error(p, dd_string_cstr(failure));
				return 1;
			}
		}
		uint8_t* buffer = (uint8_t*)dd_arena_alloc_uninit(a, COMMAND_COPY, 1);
		if (buffer == NULL)
		{
			dd_arena_restore(a, mark);
			print_error(p, (dd_string)DD_STR("Insufficient memory"));
			return 1;
		}
		uint32_t to = 0;
		if (s->host.file_create(s->host.ctx, path_text(&destination), 0, &to) != DD_OK)
		{
			dd_arena_restore(a, mark);
			print_error(p, (dd_string)DD_STR("File creation error"));
			return 1;
		}
		const bool text = ascii || !binary;
		for (size_t i = 0; i < sources.len; ++i)
		{
			if (!append_file(s, sources.items[i], to, text, dos_slice_u8_make(buffer, COMMAND_COPY)))
			{
				s->host.file_close(s->host.ctx, to);
				dd_arena_restore(a, mark);
				print_error(p, (dd_string)DD_STR("File not found"));
				return 1;
			}
		}
		if (text)
		{
			const uint8_t end = 0x1a;
			size_t put = 0;
			(void)s->host.file_write(s->host.ctx, to, dos_view_u8_make(&end, 1), &put); // COPY says nothing of the ^Z
		}
		s->host.file_close(s->host.ctx, to);
		copied = 1;
	}
	else
	{
		for (size_t i = 0; i < sources.len; ++i)
		{
			path_buf target;
			if (into_directory)
			{
				path_in_directory(&target, path_text(&destination), name_of(sources.items[i]));
			}
			else
			{
				target = destination;
			}
			if (equals_text(path_text(&target), sources.items[i]))
			{
				dd_arena_restore(a, mark);
				print_error(p, (dd_string)DD_STR("File cannot be copied onto itself"));
				return 1;
			}
			if (dos_host_copy_file(&s->host, sources.items[i], path_text(&target)) != DD_OK)
			{
				const bool source_is_file = is_file(s, sources.items[i]);
				dd_arena_restore(a, mark);
				print_error(p, source_is_file ? (dd_string)DD_STR("File creation error")
				                              : (dd_string)DD_STR("File not found"));
				return 1;
			}
			++copied;
		}
	}
	dd_arena_restore(a, mark);
	char summary[48] = {0};
	snprintf(summary, sizeof summary, "%9" PRIu32 " File(s) copied", copied);
	print_line(p, stored_text(dd_view_of(summary, sizeof summary)));
	return 0;
}

// DEL and ERASE. A file that is not there is reported, but not as a failure, since COMMAND.COM's own commands leave the
// errorlevel alone. Emptying a directory - DEL *.* or DEL of the directory - is asked first.
static uint8_t command_del(dos_machine* s, dd_string argument, const printer* p)
{
	dd_string target = dos_string_make(NULL, 0);
	dd_string rest = argument;
	dd_string word;
	while (next_word(&rest, &word))
	{
		if (word.p[0] != '/' && target.len == 0)
		{
			target = word;
		}
	}
	if (target.len == 0)
	{
		print_error(p, (dd_string)DD_STR("Required parameter missing"));
		return 1;
	}
	path_buf path;
	resolve(s, target, &path);
	if (is_directory(s, path_text(&path)))
	{
		path_buf inside;
		path_in_directory(&inside, path_text(&path), (dd_string)DD_STR("*.*"));
		path = inside;
	}
	if (names_everything(name_of(path_text(&path))) &&
	    !print_confirm(p, (dd_string)DD_STR("All files in directory will be deleted!\r\nAre you sure (Y/N)?")))
	{
		return 0;
	}
	if (has_any(path_text(&path), "*?"))
	{
		dd_arena* a = dos_machine_scratch(s);
		const dd_arena_mark mark = dd_arena_save(a);
		path_list found = {NULL, 0, 0};
		matches(s, path_text(&path), 0, a, &found);
		if (a->failed)
		{
			dd_arena_restore(a, mark);
			print_error(p, (dd_string)DD_STR("Insufficient memory"));
			return 1;
		}
		for (size_t i = 0; i < found.len; ++i)
		{
			(void)s->host.file_delete(s->host.ctx, found.items[i]); // DEL of many says nothing of one it cannot
		}
		dd_arena_restore(a, mark);
		return 0;
	}
	if (!dos_host_present(&s->host) || s->host.file_delete(s->host.ctx, path_text(&path)) != DD_OK)
	{
		print_error(p, (dd_string)DD_STR("File not found"));
	}
	return 0;
}

static uint8_t command_ren(dos_machine* s, dd_string argument, const printer* p)
{
	dd_string names[3];
	size_t count = 0;
	dd_string rest = argument;
	while (count < 3 && next_word(&rest, &names[count]))
	{
		++count;
	}
	if (count != 2)
	{
		print_error(p, count < 2 ? (dd_string)DD_STR("Required parameter missing")
		                         : (dd_string)DD_STR("Too many parameters"));
		return 1;
	}
	path_buf from;
	resolve(s, names[0], &from);
	// The new name is a name only: the file stays in its directory.
	path_buf to;
	dos_string_buf to_text = dos_string_buf_make(dos_slice_u8_make(to.text, sizeof to.text));
	dos_string_buf_add(&to_text, directory_of(path_text(&from)));
	const dd_string leaf = name_of(names[1]);
	for (size_t i = 0; i < leaf.len; ++i)
	{
		const uint8_t ch = upper(leaf.p[i]);
		dos_string_buf_add(&to_text, dos_string_make(&ch, 1));
	}
	to.len = to_text.len;
	if (!dos_host_present(&s->host) || has_any(path_text(&from), "*?") ||
	    s->host.file_rename(s->host.ctx, path_text(&from), path_text(&to)) != DD_OK)
	{
		print_error(p, (dd_string)DD_STR("Duplicate file name or File not found"));
		return 1;
	}
	dos_rename_open_files(s, path_text(&from), path_text(&to));
	return 0;
}

static uint8_t command_type(dos_machine* s, dd_string argument, const printer* p)
{
	const dd_string name = trimmed(argument);
	if (name.len == 0)
	{
		print_error(p, (dd_string)DD_STR("Required parameter missing"));
		return 1;
	}
	path_buf path;
	resolve(s, name, &path);
	uint32_t handle = 0;
	if (!dos_host_present(&s->host) ||
	    s->host.file_open(s->host.ctx, path_text(&path), DOS_OPEN_READ, &handle) != DD_OK)
	{
		print_error(p, (dd_string)DD_STR("File not found"));
		return 1;
	}
	uint8_t buffer[4096];
	for (;;)
	{
		size_t got = 0;
		if (s->host.file_read(s->host.ctx, handle, dos_slice_u8_make(buffer, sizeof buffer), &got) != DD_OK || got == 0)
		{
			break;
		}
		const void* end = memchr(buffer, 0x1a, got);
		if (end != NULL)
		{
			got = (size_t)((const uint8_t*)end - buffer);
		}
		print_raw(p, dos_string_make(buffer, got), false);
		if (end != NULL)
		{
			break;
		}
	}
	s->host.file_close(s->host.ctx, handle);
	return 0;
}

// `blank` says a blank ended the word ECHO: "echo." and its relatives, with no blank, print what follows the delimiter,
// and "echo .done" all of it.
static uint8_t command_echo(dd_string argument, bool blank, const printer* p)
{
	const dd_string text = trimmed(argument);
	if (text.len == 0)
	{
		print_line(p, (dd_string)DD_STR("ECHO is on"));
		return 0;
	}
	if (equals(text, "on") || equals(text, "off"))
	{
		return 0;
	}
	if (!blank && in_set(text.p[0], ".:;,/+[]"))
	{
		print_line(p, from_index(text, 1));
		return 0;
	}
	print_line(p, text);
	return 0;
}

static uint8_t command_cd(dos_machine* s, dd_string argument, const printer* p)
{
	const dd_string target = trimmed(argument);
	if (target.len == 0)
	{
		path_buf directory;
		print_line(p, current_directory(s, s->dos.current_drive, &directory));
		return 0;
	}
	if (target.len == 2 && target.p[1] == ':')
	{
		const uint8_t letter = upper(target.p[0]);
		if (letter < 'A' || letter > 'Z')
		{
			print_error(p, (dd_string)DD_STR("Invalid drive specification"));
			return 1;
		}
		path_buf directory;
		print_line(p, current_directory(s, (size_t)(letter - 'A'), &directory));
		return 0;
	}
	path_buf path;
	resolve(s, target, &path);
	if (!is_directory(s, path_text(&path)))
	{
		print_error(p, (dd_string)DD_STR("Invalid directory"));
		return 1;
	}
	const size_t drive = path.text[0] >= 'A' && path.text[0] <= 'C' ? (size_t)(path.text[0] - 'A') : 2;
	const dd_string cwd = path.len > 3 ? from_index(path_text(&path), 2) : (dd_string)DD_STR("");
	dos_string_buf directory = dos_string_buf_make(dd_slice_of(s->dos.cwd[drive], sizeof s->dos.cwd[drive]));
	dos_string_buf_add(&directory, cwd);
	return 0;
}

static uint8_t command_md(dos_machine* s, dd_string argument, const printer* p)
{
	path_buf path;
	resolve(s, trimmed(argument), &path);
	if (trimmed(argument).len == 0 || !dos_host_present(&s->host))
	{
		print_error(p, (dd_string)DD_STR("Required parameter missing"));
		return 1;
	}
	if (is_directory(s, path_text(&path)))
	{
		return 0; // already there is as good as made
	}
	if (s->host.make_directory(s->host.ctx, path_text(&path)) != DD_OK)
	{
		print_error(p, (dd_string)DD_STR("Unable to create directory"));
		return 1;
	}
	return 0;
}

static uint8_t command_rd(dos_machine* s, dd_string argument, const printer* p)
{
	path_buf path;
	resolve(s, trimmed(argument), &path);
	if (trimmed(argument).len == 0 || !dos_host_present(&s->host) ||
	    s->host.remove_directory(s->host.ctx, path_text(&path)) != DD_OK)
	{
		print_error(p, (dd_string)DD_STR("Invalid path, not directory,"));
		print_error(p, (dd_string)DD_STR("or directory not empty"));
		return 1;
	}
	return 0;
}

// SET and PATH show the environment. Changing it would change only the copy COMMAND.COM was given, which is gone when
// the command line ends, so an assignment is accepted and has no effect - as with COMMAND.COM /C.
static uint8_t command_set(dos_machine* s, dd_string argument, const printer* p)
{
	if (trimmed(argument).len != 0)
	{
		return 0;
	}
	const uint16_t environment = dos_read16(s, s->dos.psp_segment, 0x2c);
	uint16_t offset = 0;
	while (environment != 0 && offset < 0x7f00)
	{
		const uint32_t length = dos_environment_length(s, environment, offset);
		if (length == 0)
		{
			break;
		}
		// Shown in pieces, so an entry of any length is printed whole.
		uint8_t piece[128];
		for (size_t at = 0; at < length; at += sizeof piece)
		{
			const size_t count = length - at < sizeof piece ? length - at : sizeof piece;
			for (size_t i = 0; i < count; ++i)
			{
				piece[i] = dos_read8(s, environment, (uint16_t)(offset + at + i));
			}
			print_text(p, dos_string_make(piece, count));
		}
		print_line(p, (dd_string)DD_STR(""));
		offset = (uint16_t)(offset + length + 1);
	}
	return 0;
}

static uint8_t command_path(dos_machine* s, dd_string argument, const printer* p)
{
	if (trimmed(argument).len != 0)
	{
		return 0;
	}
	uint8_t value[4096] = {0};
	dd_string text = dos_string_make(NULL, 0);
	if (!dos_environment_value(s, 0, (dd_string)DD_STR("PATH"), dos_slice_u8_make(value, sizeof value), &text) ||
	    text.len == 0)
	{
		print_line(p, (dd_string)DD_STR("No Path"));
		return 0;
	}
	print_text(p, (dd_string)DD_STR("PATH="));
	print_line(p, text);
	return 0;
}

static uint8_t command_attrib(dos_machine* s, dd_string argument, const printer* p)
{
	uint8_t set = 0;
	uint8_t clear = 0;
	dd_string target = dos_string_make(NULL, 0);
	dd_string rest = argument;
	dd_string word;
	while (next_word(&rest, &word))
	{
		if ((word.p[0] == '+' || word.p[0] == '-') && word.len == 2)
		{
			uint8_t bit = 0;
			switch (upper(word.p[1]))
			{
			case 'R': bit = 0x01; break;
			case 'H': bit = 0x02; break;
			case 'S': bit = 0x04; break;
			case 'A': bit = 0x20; break;
			default: break;
			}
			if (word.p[0] == '+')
			{
				set = (uint8_t)(set | bit);
			}
			else
			{
				clear = (uint8_t)(clear | bit);
			}
		}
		else if (word.p[0] != '/' && target.len == 0)
		{
			target = word;
		}
	}
	if (!dos_host_present(&s->host))
	{
		return 1;
	}

	path_buf pattern;
	resolve(s, target.len != 0 ? target : (dd_string)DD_STR("*.*"), &pattern);
	dd_arena* a = dos_machine_scratch(s);
	const dd_arena_mark mark = dd_arena_save(a);
	path_list files = {NULL, 0, 0};
	if (has_any(path_text(&pattern), "*?"))
	{
		matches(s, path_text(&pattern), 0x06, a, &files);
	}
	else if (is_file(s, path_text(&pattern)))
	{
		list_push_copy(a, &files, path_text(&pattern));
	}
	if (a->failed)
	{
		dd_arena_restore(a, mark);
		print_error(p, (dd_string)DD_STR("Insufficient memory"));
		return 1;
	}
	if (files.len == 0)
	{
		dd_arena_restore(a, mark);
		print_error(p, (dd_string)DD_STR("File not found"));
		return 1;
	}

	for (size_t i = 0; i < files.len; ++i)
	{
		const dd_string file = files.items[i];
		dos_file_info info = {0};
		if (s->host.file_info(s->host.ctx, file, &info) != DD_OK)
		{
			continue;
		}
		if (set == 0 && clear == 0)
		{
			char row[160] = {0};
			snprintf(row, sizeof row, "%c  %c%c%c     %.*s", (info.attributes & 0x20) ? 'A' : ' ',
			         (info.attributes & 0x04) ? 'S' : ' ', (info.attributes & 0x02) ? 'H' : ' ',
			         (info.attributes & 0x01) ? 'R' : ' ', (int)file.len, (const char*)file.p);
			print_line(p, stored_text(dd_view_of(row, sizeof row)));
			continue;
		}
		const uint8_t attributes = (uint8_t)(((info.attributes & 0x27) & ~clear) | set);
		if (s->host.file_set_attributes(s->host.ctx, file, attributes) != DD_OK)
		{
			dd_arena_restore(a, mark);
			print_error(p, (dd_string)DD_STR("Access denied"));
			return 1;
		}
	}
	dd_arena_restore(a, mark);
	return 0;
}

static uint8_t command_dir(dos_machine* s, dd_string argument, const printer* p)
{
	if (!dos_host_present(&s->host))
	{
		return 1;
	}

	dd_string target = dos_string_make(NULL, 0);
	dd_string rest = argument;
	dd_string word;
	while (next_word(&rest, &word))
	{
		if (word.p[0] != '/' && target.len == 0)
		{
			target = word;
		}
	}
	path_buf pattern;
	resolve(s, target.len != 0 ? target : (dd_string)DD_STR("*.*"), &pattern);
	if (is_directory(s, path_text(&pattern)))
	{
		path_buf inside;
		path_in_directory(&inside, path_text(&pattern), (dd_string)DD_STR("*.*"));
		pattern = inside;
	}

	print_line(p, (dd_string)DD_STR(""));
	uint8_t heading[160];
	dos_string_buf heading_text = dos_string_buf_make(dos_slice_u8_make(heading, sizeof heading));
	dos_string_buf_add(&heading_text, (dd_string)DD_STR(" Directory of "));
	dos_string_buf_add(&heading_text, path_text(&pattern));
	print_line(p, dos_string_buf_text(&heading_text));
	print_line(p, (dd_string)DD_STR(""));

	dos_file_info info = {0};
	uint32_t search = 0;
	if (s->host.find_first(s->host.ctx, path_text(&pattern), 0x10, &search, &info) != DD_OK)
	{
		print_line(p, (dd_string)DD_STR("File not found"));
		print_line(p, (dd_string)DD_STR(""));
		return 0;
	}

	uint32_t files = 0;
	uint32_t directories = 0;
	uint32_t total = 0;
	do
	{
		char name[16] = {0};
		char extension[8] = {0};
		// "." and ".." are names, not an empty name with an extension.
		const char* dot = strchr(info.name, '.');
		if (dot != NULL && dot != info.name)
		{
			snprintf(name, sizeof name, "%.*s", (int)(dot - info.name), info.name);
			snprintf(extension, sizeof extension, "%s", dot + 1);
		}
		else
		{
			snprintf(name, sizeof name, "%s", info.name);
		}

		char size[20] = {0};
		if (info.directory)
		{
			snprintf(size, sizeof size, "%s", "<DIR>");
			++directories;
		}
		else
		{
			format_size(info.size, dd_slice_of(size, sizeof size));
			++files;
			total += info.size;
		}

		char row[80] = {0};
		snprintf(row, sizeof row, "%-8s %-3s %13s   %02" PRIu32 "-%02" PRIu32 "-%04" PRIu32 "  %2" PRIu32 ":%02" PRIu32,
		         name, extension, size, (uint32_t)((info.dos_date >> 5) & 0x0f), (uint32_t)(info.dos_date & 0x1f),
		         (uint32_t)(1980 + (info.dos_date >> 9)), (uint32_t)((info.dos_time >> 11) & 0x1f),
		         (uint32_t)((info.dos_time >> 5) & 0x3f));
		print_line(p, stored_text(dd_view_of(row, sizeof row)));
	} while (s->host.find_next(s->host.ctx, search, &info) == DD_OK);
	s->host.find_close(s->host.ctx, search);

	char bytes[24] = {0};
	format_size(total, dd_slice_of(bytes, sizeof bytes));
	char summary[96] = {0};
	snprintf(summary, sizeof summary, "%9" PRIu32 " file(s) %14s bytes", files, bytes);
	print_line(p, stored_text(dd_view_of(summary, sizeof summary)));
	char free_text[24] = {0};
	format_size(s->host.free_space(s->host.ctx), dd_slice_of(free_text, sizeof free_text));
	snprintf(summary, sizeof summary, "%9" PRIu32 " dir(s)  %14s bytes free", directories, free_text);
	print_line(p, stored_text(dd_view_of(summary, sizeof summary)));
	print_line(p, (dd_string)DD_STR(""));
	return 0;
}

// BREAK and VERIFY: show the setting, or turn it on or off.
static uint8_t command_switch(const char* name, dd_string argument, bool* setting, const printer* p)
{
	const dd_string value = trimmed(argument);
	if (value.len == 0)
	{
		char text[32] = {0};
		snprintf(text, sizeof text, "%s is %s", name, *setting ? "on" : "off");
		print_line(p, stored_text(dd_view_of(text, sizeof text)));
		return 0;
	}
	if (equals(value, "on"))
	{
		*setting = true;
	}
	else if (equals(value, "off"))
	{
		*setting = false;
	}
	else
	{
		print_error(p, (dd_string)DD_STR("Must specify ON or OFF"));
		return 1;
	}
	return 0;
}

// The host's wall clock; with no host, the defaults the program has always seen.
static dos_wall_time clock_now(dos_machine* s)
{
	dos_wall_time now = {.year = 1990, .month = 1, .day = 1, .weekday = 1};
	if (dos_host_present(&s->host))
	{
		s->host.clock(s->host.ctx, &now);
	}
	return now;
}

// Whether base names a file: as it is when has_extension, else with .COM, .EXE or .BAT added, in that order.
static bool try_program(dos_machine* s, dd_string base, bool has_extension, path_buf* found)
{
	static const char* const extensions[] = {".COM", ".EXE", ".BAT"};
	path_buf path;
	if (has_extension)
	{
		resolve(s, base, &path);
		if (!is_file(s, path_text(&path)))
		{
			return false;
		}
		*found = path;
		return true;
	}
	for (size_t i = 0; i < sizeof extensions / sizeof extensions[0]; ++i)
	{
		path_buf with_extension;
		path_build(&with_extension, base, dd_string_cstr(extensions[i]), (dd_string)DD_STR(""));
		resolve(s, path_text(&with_extension), &path);
		if (is_file(s, path_text(&path)))
		{
			*found = path;
			return true;
		}
	}
	return false;
}

// Finds the program a command names, as COMMAND.COM does: as given if it has a path, otherwise in the current directory
// and then along PATH, and with .COM, .EXE and then .BAT tried when it has no extension.
static bool find_program(dos_machine* s, dd_string command, uint16_t environment, path_buf* found)
{
	if (!dos_host_present(&s->host))
	{
		return false;
	}
	const dd_string leaf = name_of(command);
	const size_t dot = last_of(leaf, '.');
	const bool has_extension = dot != leaf.len;
	if (has_extension)
	{
		const dd_string extension = from_index(leaf, dot);
		if (!equals(extension, ".com") && !equals(extension, ".exe") && !equals(extension, ".bat"))
		{
			return false;
		}
	}

	if (try_program(s, command, has_extension, found))
	{
		return true;
	}
	if (has_any(command, "\\/:"))
	{
		return false;
	}

	uint8_t path_value[4096] = {0};
	dd_string entries = dos_string_make(NULL, 0);
	if (!dos_environment_value(s, environment, (dd_string)DD_STR("PATH"),
	                           dos_slice_u8_make(path_value, sizeof path_value), &entries))
	{
		return false;
	}
	size_t at = 0;
	while (at < entries.len)
	{
		const size_t end = find_from(entries, at, ';');
		const dd_string directory = trimmed(dos_string_sub(entries, at, end - at));
		at = end + 1;
		if (directory.len == 0)
		{
			continue;
		}
		path_buf candidate;
		path_in_directory(&candidate, directory, command);
		if (try_program(s, path_text(&candidate), has_extension, found))
		{
			return true;
		}
	}
	return false;
}

static void release_files(dos_machine* s, uint8_t input, uint8_t output)
{
	dos_release_file(s, input);
	dos_release_file(s, output);
}

static dos_command_result run_simple_line(dos_machine* s, dd_string line, uint16_t environment, uint8_t* error,
                                          const printer* p);

static dos_command_result nesting_limit(const printer* p)
{
	print_error(p, (dd_string)DD_STR("Command nesting limit exceeded"));
	set_return_code(p->s, 1);
	return DOS_COMMAND_DONE;
}

// The index of the first "==" in text; the length of text if there is none.
static size_t find_double_equals(dd_string text)
{
	for (size_t i = 0; i + 1 < text.len; ++i)
	{
		if (text.p[i] == '=' && text.p[i + 1] == '=')
		{
			return i;
		}
	}
	return text.len;
}

// IF [NOT] ERRORLEVEL n, IF [NOT] EXIST file, IF [NOT] a==b - yield the rest of the line if the condition holds.
static bool if_command(const printer* p, dd_string argument, dd_string* next)
{
	dos_machine* s = p->s;
	dd_string q = skip_blanks(argument);
	bool negate = false;
	if (starts_with_word(q, "not"))
	{
		negate = true;
		q = skip_blanks(from_index(q, 3));
	}

	bool holds = false;
	if (starts_with_word(q, "errorlevel"))
	{
		// A fresh COMMAND.COM /C has run nothing yet, so its errorlevel is 0.
		q = skip_blanks(from_index(q, 10));
		const int32_t level = parse_level(q);
		q = from_index(q, find_blank(q, 0));
		holds = level <= 0;
	}
	else if (starts_with_word(q, "exist"))
	{
		q = skip_blanks(from_index(q, 5));
		const size_t end = find_blank(q, 0);
		path_buf path;
		resolve(s, dos_string_sub(q, 0, end), &path);
		q = from_index(q, end);
		if (has_any(path_text(&path), "*?"))
		{
			dd_arena* a = dos_machine_scratch(s);
			const dd_arena_mark mark = dd_arena_save(a);
			path_list found = {NULL, 0, 0};
			matches(s, path_text(&path), 0, a, &found);
			if (a->failed)
			{
				dd_arena_restore(a, mark);
				print_error(p, (dd_string)DD_STR("Insufficient memory"));
				set_return_code(s, 1);
				return false;
			}
			holds = found.len != 0;
			dd_arena_restore(a, mark);
		}
		else
		{
			holds = is_file(s, path_text(&path));
		}
	}
	else
	{
		const size_t equal = find_double_equals(q);
		if (equal == q.len)
		{
			set_return_code(s, 1);
			return false;
		}
		const dd_string left = trimmed(dos_string_sub(q, 0, equal));
		q = skip_blanks(from_index(q, equal + 2));
		const size_t end = find_blank(q, 0);
		const dd_string right = dos_string_sub(q, 0, end);
		q = from_index(q, end);
		holds = dd_string_eq(left, right);
	}
	if (negate)
	{
		holds = !holds;
	}
	if (!holds)
	{
		set_return_code(s, 0);
		return false;
	}
	*next = q;
	return true;
}

// FOR %v IN (set) DO command. Every item runs, but only built-in commands can: a program started for one item would
// leave the rest unrun.
static dos_command_result run_for(dos_machine* s, dd_string argument, uint16_t environment, uint8_t* error,
                                  uint32_t depth, const printer* p)
{
	dd_string q = skip_blanks(argument);
	const size_t variable_end = find_blank(q, 0);
	const dd_string variable = dos_string_sub(q, 0, variable_end);
	q = skip_blanks(from_index(q, variable_end));
	const size_t open = find_from(q, 0, '(');
	const size_t close = open < q.len ? find_from(q, open, ')') : q.len;
	const size_t action = close < q.len ? find_from(q, close, ' ') : q.len;
	if (variable.len < 2 || variable.p[0] != '%' || !starts_with_word(q, "in") || close == q.len || action == q.len ||
	    !starts_with_word(skip_blanks(from_index(q, action)), "do"))
	{
		print_error(p, (dd_string)DD_STR("Syntax error"));
		set_return_code(s, 1);
		return DOS_COMMAND_DONE;
	}
	const dd_string after_do = skip_blanks(from_index(q, action));
	const dd_string command = skip_blanks(from_index(after_do, 2));
	const dd_string list = dos_string_sub(q, open + 1, close - open - 1);

	dd_arena* a = dos_machine_scratch(s);
	const dd_arena_mark mark = dd_arena_save(a);
	path_list items = {NULL, 0, 0};
	dd_string rest = list;
	dd_string item;
	while (next_word(&rest, &item))
	{
		if (!has_any(item, "*?"))
		{
			list_push(a, &items, item);
			continue;
		}
		path_buf pattern;
		resolve(s, item, &pattern);
		const size_t first = items.len;
		matches(s, path_text(&pattern), 0, a, &items);
		for (size_t i = first; i < items.len; ++i)
		{
			items.items[i] = name_of(items.items[i]);
		}
	}
	if (a->failed)
	{
		dd_arena_restore(a, mark);
		print_error(p, (dd_string)DD_STR("Insufficient memory"));
		set_return_code(s, 1);
		return DOS_COMMAND_DONE;
	}

	dos_command_result result = DOS_COMMAND_DONE;
	for (size_t i = 0; i < items.len; ++i)
	{
		// Each occurrence of the variable in the command becomes the item; the text put in is not searched again.
		uint8_t line_text[COMMAND_LINE];
		dos_string_buf expanded = dos_string_buf_make(dos_slice_u8_make(line_text, sizeof line_text));
		for (size_t at = 0; at < command.len;)
		{
			if (command.len - at >= variable.len && memcmp(command.p + at, variable.p, variable.len) == 0)
			{
				dos_string_buf_add(&expanded, items.items[i]);
				at += variable.len;
			}
			else
			{
				dos_string_buf_add(&expanded, dos_string_make(command.p + at, 1));
				++at;
			}
		}
		const dd_string line = dos_string_buf_text(&expanded);
		uint8_t name_text[COMMAND_WORD];
		dd_string unused;
		const size_t length = dos_command_split(line, dos_slice_u8_make(name_text, sizeof name_text), &unused, NULL);
		if (!is_builtin(dos_string_make(name_text, length)))
		{
			print_error(p, (dd_string)DD_STR("FOR can run built-in commands only"));
			set_return_code(s, 1);
			break;
		}
		if (depth == COMMAND_NESTING)
		{
			result = nesting_limit(p);
			break;
		}
		result = run_simple_line(s, line, environment, error, p);
		if (result != DOS_COMMAND_DONE)
		{
			break;
		}
	}
	dd_arena_restore(a, mark);
	return result;
}

// Carries out a command line: a built-in, a program the host supplies, or a program started as the caller's child.
static dos_command_result run_simple_line(dos_machine* s, dd_string line, uint16_t environment, uint8_t* error,
                                          const printer* p)
{
	// Take out the redirections; what is left is the command.
	uint8_t rest_text[COMMAND_LINE];
	dos_string_buf rest = dos_string_buf_make(dos_slice_u8_make(rest_text, sizeof rest_text));
	dd_string input_name = dos_string_make(NULL, 0);
	dd_string output_name = dos_string_make(NULL, 0);
	bool append = false;
	bool quoted = false;
	size_t q = 0;
	while (q < line.len)
	{
		if (line.p[q] == '"')
		{
			quoted = !quoted;
		}
		if (quoted || (line.p[q] != '<' && line.p[q] != '>' && line.p[q] != '|'))
		{
			dos_string_buf_add(&rest, dos_string_make(&line.p[q], 1));
			++q;
			continue;
		}
		if (line.p[q] == '|')
		{
			print_error(p, (dd_string)DD_STR("Pipes are not supported"));
			set_return_code(s, 1);
			return DOS_COMMAND_DONE;
		}
		const bool is_input = line.p[q] == '<';
		if (!is_input && q + 1 < line.len && line.p[q + 1] == '>')
		{
			append = true;
			++q;
		}
		size_t name_at = q + 1;
		while (name_at < line.len && is_blank(line.p[name_at]))
		{
			++name_at;
		}
		size_t name_end = name_at;
		while (name_end < line.len && !is_blank(line.p[name_end]) && !in_set(line.p[name_end], "<>|"))
		{
			++name_end;
		}
		if (is_input)
		{
			input_name = dos_string_sub(line, name_at, name_end - name_at);
		}
		else
		{
			output_name = dos_string_sub(line, name_at, name_end - name_at);
		}
		q = name_end;
	}

	bool separated = true;
	uint8_t word[COMMAND_WORD];
	dd_string argument;
	const size_t length = dos_command_split(dos_string_buf_text(&rest), dos_slice_u8_make(word, sizeof word), &argument,
	                                        &separated);
	const dd_string command = dos_string_make(word, length);
	if (length == 0)
	{
		set_return_code(s, 0);
		return DOS_COMMAND_DONE;
	}

	// A drive on its own selects it.
	if (command.len == 2 && command.p[1] == ':')
	{
		const uint8_t letter = upper(command.p[0]);
		if (letter >= 'A' && letter <= 'C')
		{
			s->dos.current_drive = (uint8_t)(letter - 'A');
		}
		set_return_code(s, 0);
		return DOS_COMMAND_DONE;
	}

	uint8_t input = DOS_NO_FILE;
	uint8_t output = DOS_NO_FILE;
	if (input_name.len != 0)
	{
		path_buf input_path;
		if (dos_open_file(s, resolve(s, input_name, &input_path), DOS_OPEN_READ, false, false, 0, &input) != DD_OK)
		{
			print_error(p, (dd_string)DD_STR("File not found"));
			set_return_code(s, 1);
			return DOS_COMMAND_DONE;
		}
	}
	if (output_name.len != 0)
	{
		path_buf output_path;
		if (dos_open_file(s, resolve(s, output_name, &output_path), DOS_OPEN_WRITE, !append, append, 0, &output) !=
		    DD_OK)
		{
			release_files(s, input, output);
			print_error(p, (dd_string)DD_STR("File creation error"));
			set_return_code(s, 1);
			return DOS_COMMAND_DONE;
		}
	}

	if (is_builtin(command))
	{
		// The caller's own standard handles point at the redirections while the command runs, and back again
		// afterwards.
		const uint8_t saved_input = input != DOS_NO_FILE ? dos_point_handle(s, 0, input) : (uint8_t)DOS_NO_FILE;
		const uint8_t saved_output = output != DOS_NO_FILE ? dos_point_handle(s, 1, output) : (uint8_t)DOS_NO_FILE;
		uint8_t code = 0;
		(void)dos_command_builtin(s, command, argument, p->out, &code, separated); // is_builtin said it is one
		if (input != DOS_NO_FILE)
		{
			dos_release_file(s, dos_point_handle(s, 0, saved_input));
		}
		if (output != DOS_NO_FILE)
		{
			dos_release_file(s, dos_point_handle(s, 1, saved_output));
		}
		set_return_code(s, code);
		return DOS_COMMAND_DONE;
	}

	uint8_t tail_text[COMMAND_LINE];
	dos_string_buf tail = dos_string_buf_make(dos_slice_u8_make(tail_text, sizeof tail_text));
	if (argument.len != 0)
	{
		dos_string_buf_add(&tail, (dd_string)DD_STR(" "));
		dos_string_buf_add(&tail, argument);
	}

	// A program the host stands in for, found by name alone.
	if (dos_host_present(&s->host))
	{
		uint8_t name_text[COMMAND_NAME] = {0};
		const dd_string base = name_of(command);
		size_t n = 0;
		while (n < base.len && n < COMMAND_NAME - 1 && base.p[n] != '.')
		{
			name_text[n] = upper(base.p[n]);
			++n;
		}
		path_buf directory;
		current_directory(s, s->dos.current_drive, &directory);
		uint8_t code = 0;
		if (dos_host_run_native(&s->host, dos_string_make(name_text, n), dos_string_buf_text(&tail),
		                        path_text(&directory), &code) == DD_OK)
		{
			release_files(s, input, output);
			set_return_code(s, code);
			return DOS_COMMAND_DONE;
		}
	}

	path_buf path;
	if (!find_program(s, command, environment, &path))
	{
		release_files(s, input, output);
		print_error(p, (dd_string)DD_STR("Bad command or file name"));
		set_return_code(s, 1);
		return DOS_COMMAND_DONE;
	}
	if (is_batch(path_text(&path)))
	{
		release_files(s, input, output);
		print_error(p, (dd_string)DD_STR("Batch files are not supported"));
		set_return_code(s, 1);
		return DOS_COMMAND_DONE;
	}

	// The redirections go to the child, whose standard handles take them over; when it ends, closing its handles closes
	// them.
	if (!dos_start_child(s, path_text(&path), dos_string_buf_text(&tail), environment, input, output, error))
	{
		release_files(s, input, output);
		print_error(p, *error == 8 ? (dd_string)DD_STR("Program too big to fit in memory")
		                           : (dd_string)DD_STR("Bad command or file name"));
		set_return_code(s, 1);
		return DOS_COMMAND_DONE;
	}
	return DOS_COMMAND_STARTED;
}

static dos_command_result run_line(dos_machine* s, dd_string line, uint16_t environment, uint8_t* error)
{
	static const dos_command_output standard = {handle_output, handle_clear, handle_confirm, NULL};
	const printer p = {s, &standard};
	for (uint32_t depth = 0; depth <= COMMAND_NESTING; ++depth)
	{
		// IF and CALL leave only their remaining text to run; FOR runs each built-in directly.
		uint8_t word[COMMAND_WORD];
		dd_string argument;
		const size_t length = dos_command_split(line, dos_slice_u8_make(word, sizeof word), &argument, NULL);
		const dd_string command = dos_string_make(word, length);
		if (equals(command, "if"))
		{
			if (!if_command(&p, argument, &line))
			{
				return DOS_COMMAND_DONE;
			}
		}
		else if (equals(command, "call"))
		{
			line = argument;
		}
		else if (equals(command, "for"))
		{
			return run_for(s, argument, environment, error, depth, &p);
		}
		else
		{
			return run_simple_line(s, line, environment, error, &p);
		}
	}
	return nesting_limit(&p);
}

size_t dos_command_split(dd_string line, dd_slice_u8 command, dd_string* argument, bool* separated)
{
	const size_t cap = command.len != 0 ? command.len - 1 : 0;
	size_t p = 0;
	while (p < line.len && is_blank(line.p[p]))
	{
		++p;
	}
	size_t length = 0;
	while (p < line.len && !is_blank(line.p[p]) && !in_set(line.p[p], "/;,=<>|+") && length < cap)
	{
		// A built-in name runs straight into its argument in "echo.", "cd\" and "cd..", where a program's name would
		// carry on.
		if (in_set(line.p[p], ".\\:[]") && length > 1 && is_builtin(dos_string_make(command.p, length)))
		{
			break;
		}
		command.p[length++] = line.p[p++];
	}
	if (command.len != 0)
	{
		command.p[length] = 0;
	}
	if (separated != NULL)
	{
		*separated = p < line.len && is_blank(line.p[p]);
	}
	*argument = skip_blanks(from_index(line, p));
	return length;
}

bool dos_command_builtin(dos_machine* s, dd_string name, dd_string argument, const dos_command_output* out,
                         uint8_t* exit_code, bool separated)
{
	const printer p = {s, out};
	*exit_code = 0;
	if (equals(name, "copy"))
	{
		*exit_code = command_copy(s, argument, &p);
	}
	else if (equals(name, "del") || equals(name, "erase"))
	{
		*exit_code = command_del(s, argument, &p);
	}
	else if (equals(name, "ren") || equals(name, "rename"))
	{
		*exit_code = command_ren(s, argument, &p);
	}
	else if (equals(name, "type"))
	{
		*exit_code = command_type(s, argument, &p);
	}
	else if (equals(name, "echo"))
	{
		*exit_code = command_echo(argument, separated, &p);
	}
	else if (equals(name, "cd") || equals(name, "chdir"))
	{
		*exit_code = command_cd(s, argument, &p);
	}
	else if (equals(name, "md") || equals(name, "mkdir"))
	{
		*exit_code = command_md(s, argument, &p);
	}
	else if (equals(name, "rd") || equals(name, "rmdir"))
	{
		*exit_code = command_rd(s, argument, &p);
	}
	else if (equals(name, "set"))
	{
		*exit_code = command_set(s, argument, &p);
	}
	else if (equals(name, "path"))
	{
		*exit_code = command_path(s, argument, &p);
	}
	else if (equals(name, "attrib"))
	{
		*exit_code = command_attrib(s, argument, &p);
	}
	else if (equals(name, "dir"))
	{
		*exit_code = command_dir(s, argument, &p);
	}
	else if (equals(name, "cls"))
	{
		if (out->clear != NULL)
		{
			out->clear(s, out->context);
		}
	}
	else if (equals(name, "ver"))
	{
		char text[48] = {0};
		snprintf(text, sizeof text, "libdos - DOS %" PRIu8 ".%02" PRIu8 " compatible", s->dos.config.version_major,
		         s->dos.config.version_minor);
		print_line(&p, stored_text(dd_view_of(text, sizeof text)));
	}
	else if (equals(name, "vol"))
	{
		print_line(&p, (dd_string)DD_STR(" Volume in drive C has no label"));
	}
	else if (equals(name, "date") || equals(name, "time"))
	{
		static const char* const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
		const dos_wall_time now = clock_now(s);
		char text[64] = {0};
		if (equals(name, "date"))
		{
			snprintf(text, sizeof text, "Current date is %s %02" PRIu8 "-%02" PRIu8 "-%04" PRIu16,
			         days[now.weekday % 7], now.month, now.day, now.year);
		}
		else
		{
			snprintf(text, sizeof text, "Current time is %2" PRIu8 ":%02" PRIu8 ":%02" PRIu8 ".%02" PRIu8, now.hour,
			         now.minute, now.second, now.hundredths);
		}
		print_line(&p, stored_text(dd_view_of(text, sizeof text)));
	}
	else if (equals(name, "break"))
	{
		*exit_code = command_switch("BREAK", argument, &s->dos.ctrl_break, &p);
	}
	else if (equals(name, "verify"))
	{
		bool verify = s->dos.verify != 0;
		*exit_code = command_switch("VERIFY", argument, &verify, &p);
		s->dos.verify = verify ? 1 : 0;
	}
	else if (equals(name, "pause"))
	{
		print_text(&p, (dd_string)DD_STR("Strike a key when ready . . . "));
		uint8_t key = 0;
		const uint8_t file = dos_handle_file(s, 0);
		const bool keyboard = file != DOS_NO_FILE && s->dos.files[file].device == DOS_DEVICE_CON &&
		                      !dos_host_console_owned(&s->host);
		if (!keyboard)
		{
			size_t got = 0;
			// Any key will do, and so will none: at the end of the input the pause is over.
			(void)dos_read_handle(s, 0, dos_slice_u8_make(&key, 1), &got);
		}
		print_line(&p, (dd_string)DD_STR(""));
	}
	else if (equals(name, "rem") || equals(name, "ctty") || equals(name, "goto") || equals(name, "shift") ||
	         equals(name, "exit"))
	{
		// Nothing to do outside a batch file or an interactive COMMAND.COM.
	}
	else
	{
		return false;
	}
	return true;
}

dos_command_result dos_command_exec(dos_machine* s, dd_string tail, uint16_t environment, uint8_t* error)
{
	const dd_string p = skip_blanks(tail);
	if (p.len < 2 || p.p[0] != '/' || (p.p[1] != 'c' && p.p[1] != 'C'))
	{
		return DOS_COMMAND_NOT_A_COMMAND;
	}
	*error = 0;
	return run_line(s, from_index(p, 2), environment, error);
}
