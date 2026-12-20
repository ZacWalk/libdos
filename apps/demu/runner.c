/* libdos by Zac Walker
 *
 * demu as a program runner, made for the 1988 MS-DOS build tools:
 *
 *     demu [options] program [arguments]
 *
 * The program runs headlessly to its end, with its console on stdin, stdout and stderr and its exit code returned. A
 * directory on the host is presented as drive C:; the environment variables a build tool
 * reads are passed in with their paths moved onto that drive. The drive is the folder host, whose table the runner
 * copies and changes: the console is the terminal, the date is fixed, and LIB is lib-omf.c's. */

#include "demu.h"

#include "lib-omf.h"
#include "terminal.h"

#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/system.h"

#include <stdio.h>
#include <string.h>

enum
{
	/* The variables the runner passes in at the most: COMSPEC and the seven a build tool reads; -e adds its own. */
	RUNNER_VARIABLES = 8,
	/* The longest current directory DOS takes, and so where a longer one is explained. */
	DOS_DIRECTORY_MAX = 66,
	/* A translated variable's room: DOS's environment holds 4 KB in all, so one past this is too big for it anyway. */
	VARIABLE_MAX = 8192,
	/* The longest value a host variable may have: Windows' own limit. */
	HOST_VALUE_MAX = 32768,
	/* The cycles the runner gives the machine at a time. */
	RUN_SLICE = 50000000
};

/* The runner's state, which the table's entries reach through the folder host's owner: the drive, the allocator LIB
   takes its memory from, whether the run is verbose, LIB's directory, and the paths a run works out, too large for a
   frame. */
typedef struct runner_state
{
	dos_folder_host* drive;
	const dd_allocator* alloc;
	bool verbose;
	bool windows;
	char separator;
	char lib_directory[DEMU_PATH_MAX]; /* the DOS directory LIB was started in */
	char root[DEMU_PATH_MAX];          /* the drive's folder, made comparable */
	char program[DEMU_PATH_MAX];
	char dos_program[DEMU_PATH_MAX];
	char dos_cwd[DEMU_PATH_MAX];
	char cwd[DEMU_PATH_MAX];
	char drive_root[DEMU_PATH_MAX]; /* -r, or the root of the current drive */
	char full[DEMU_PATH_MAX];       /* a path made comparable */
	char absolute[DEMU_PATH_MAX];
	char entry[DEMU_PATH_MAX];
	char mapped[DEMU_PATH_MAX];
	char lib_path[DEMU_PATH_MAX];
	char variable[VARIABLE_MAX];
	uint8_t canonical[DEMU_PATH_MAX];
	uint8_t value[HOST_VALUE_MAX];
} runner_state;

static runner_state runner;

static runner_state* state_of(void* ctx)
{
	return (runner_state*)dos_folder_host_owner((const dos_folder_host*)ctx);
}

static bool is(const char* text, const char* literal)
{
	return strcmp(text, literal) == 0;
}

static void complain(const char* text)
{
	demu_write(SYS_STREAM_ERR, dd_string_cstr(text));
}

/* ---- The table ---------------------------------------------------------------------------------------------- */

static void print_trace(dd_string text)
{
	char line[DOS_FOLDER_PATH_MAX + 32];
	const int n = snprintf(line, sizeof line, "[demu] %.*s\n", demu_width(text.len), demu_chars(text));
	demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line), n);
}

static bool runner_console_write(void* ctx, uint16_t handle, dd_view_u8 data)
{
	(void)ctx;
	/* Unbuffered, so a log that merges the two streams keeps them in order. A stream that cannot be written has nowhere
	   to say so. */
	(void)sys_stream_write(handle == 2 ? SYS_STREAM_ERR : SYS_STREAM_OUT, data, NULL);
	return true;
}

static dd_status runner_console_read(void* ctx, dd_slice_u8 data, size_t* got)
{
	(void)ctx;
	*got = data.len != 0 ? demu_terminal_read(data) : 0;
	return DD_OK;
}

/* A key pressed at the terminal, or bytes still to come from the file or pipe standard input was redirected from. */
static bool runner_console_ready(void* ctx)
{
	(void)ctx;
	return demu_terminal_ready();
}

static bool runner_console_is_device(void* ctx, uint16_t handle)
{
	(void)ctx;
	return demu_terminal_is_device(handle);
}

/* A fixed date, so that a build comes out the same whenever it is run, and the real time of day, which CL folds into
   the names of its temporary files. */
static void runner_clock(void* ctx, dos_wall_time* now)
{
	dos_folder_host_clock((dos_folder_host*)ctx, now);
	now->year = 1988;
	now->month = 6;
	now->day = 15;
	now->weekday = 3;
}

/* A name as DOS takes it - on drive C:, from the root with a leading backslash and from LIB's directory without - then
   the host's file under the root. A name for another drive, or one that climbs out of the root, is refused. */
static bool map_lib_name(void* ctx, dd_string name, dd_slice_u8 out, size_t* length)
{
	runner_state* state = (runner_state*)ctx;
	dd_string rest = name;
	if (rest.len >= 2 && rest.p[1] == ':')
	{
		if (demu_upper((char)rest.p[0]) != 'C')
		{
			return false;
		}
		rest = dd_string_make(rest.p + 2, rest.len - 2);
	}
	int made = 0;
	if (rest.len != 0 && (rest.p[0] == '\\' || rest.p[0] == '/'))
	{
		made = snprintf(state->lib_path, sizeof state->lib_path, "C:%.*s", demu_width(rest.len), demu_chars(rest));
	}
	else
	{
		const size_t directory = strlen(state->lib_directory);
		const bool ends = directory != 0 && state->lib_directory[directory - 1] == '\\';
		made = snprintf(state->lib_path, sizeof state->lib_path, "%s%s%.*s", state->lib_directory, ends ? "" : "\\",
		                demu_width(rest.len), demu_chars(rest));
	}
	if (made <= 0 || (size_t)made >= sizeof state->lib_path || out.len == 0)
	{
		return false;
	}
	return dos_folder_host_to_host_path(state->drive, dd_string_cstr(state->lib_path), out, length) == DD_OK;
}

/* LIB.EXE is an OS/2 bound executable; the library manager in lib-omf.c does its work, on the files LIB's names reach
   from the DOS directory the program was in. */
static dd_status runner_run_native(void* ctx, dd_string name, dd_string tail, dd_string directory, uint8_t* exit_code)
{
	runner_state* state = state_of(ctx);
	if (!dd_string_eq(name, dd_string_cstr("LIB")))
	{
		return DD_NOT_FOUND;
	}
	(void)snprintf(state->lib_directory, sizeof state->lib_directory, "%.*s", demu_width(directory.len),
	               demu_chars(directory));
	const demu_lib_files files = {map_lib_name, state};
	*exit_code = demu_lib_run(tail, &files, state->verbose, state->alloc);
	return DD_OK;
}

static void runner_trace(void* ctx, dd_string text)
{
	if (state_of(ctx)->verbose)
	{
		print_trace(text);
	}
}

/* The folder host's own verbose lines are the runner's trace lines. */
static void runner_log(void* owner, dd_string line)
{
	if (((const runner_state*)owner)->verbose)
	{
		print_trace(line);
	}
}

/* The runner's table: the folder host's, with its console, clock, native programs and traces replaced. Each entry
   reaches the runner's state through the folder host, which is the table's ctx. */
static dos_host runner_table(dos_folder_host* drive)
{
	dos_host table = dos_folder_host_table(drive);
	table.console_write = runner_console_write;
	table.console_read = runner_console_read;
	table.console_ready = runner_console_ready;
	table.console_is_device = runner_console_is_device;
	table.clock = runner_clock;
	table.run_native = runner_run_native;
	table.trace = runner_trace;
	return table;
}

/* ---- Paths -------------------------------------------------------------------------------------------------- */

static bool is_separator(char c)
{
	return c == runner.separator || (runner.windows && c == '/');
}

/* Whether an entry of a variable is a path on the host, from its root: "C:\..." on Windows, "/..." on POSIX. */
static bool host_absolute(const char* path)
{
	if (runner.windows)
	{
		const bool letter = (path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z');
		return letter && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
	}
	return path[0] == '/';
}

/* Whether a path starts at a root: as host_absolute says, or a share's "\\server\share" on Windows. */
static bool rooted(const char* path)
{
	return host_absolute(path) ||
	       (runner.windows && (path[0] == '\\' || path[0] == '/') && (path[1] == '\\' || path[1] == '/'));
}

/* The canonical path of path, which must be there, into runner.full: false when the system cannot say. */
static bool canonical(dd_string path)
{
	dd_string out;
	if (sys_path_canonical(path, dd_slice_u8_make(runner.canonical, sizeof runner.canonical), &out, NULL) != DD_OK)
	{
		return false;
	}
	const int made = snprintf(runner.full, sizeof runner.full, "%.*s", demu_width(out.len), demu_chars(out));
	return made > 0 && (size_t)made < sizeof runner.full;
}

/* Appends tail to runner.full one part at a time, a "." part dropped and a ".." part taking the last one away, but
   never the root. */
static void append_lexically(const char* tail)
{
	size_t length = strlen(runner.full);
	size_t root = 0;
	while (root < length && (is_separator(runner.full[root]) || runner.full[root] == ':' ||
	                         (root == 0 && runner.windows && length > 1 && runner.full[1] == ':')))
	{
		++root;
	}
	const char* p = tail;
	while (*p != 0)
	{
		while (is_separator(*p))
		{
			++p;
		}
		const char* start = p;
		while (*p != 0 && !is_separator(*p))
		{
			++p;
		}
		const size_t part = (size_t)(p - start);
		if (part == 0 || (part == 1 && start[0] == '.'))
		{
			continue;
		}
		if (part == 2 && start[0] == '.' && start[1] == '.')
		{
			while (length > root && !is_separator(runner.full[length - 1]))
			{
				--length;
			}
			while (length > root && is_separator(runner.full[length - 1]))
			{
				--length;
			}
			runner.full[length] = 0;
			continue;
		}
		const bool slash = length != 0 && !is_separator(runner.full[length - 1]);
		if (length + (slash ? 1 : 0) + part + 1 > sizeof runner.full)
		{
			return;
		}
		if (slash)
		{
			runner.full[length++] = runner.separator;
		}
		memcpy(runner.full + length, start, part);
		length += part;
		runner.full[length] = 0;
	}
}

/* A path in the form a comparison can rely on, into runner.full: full, with links followed and on Windows any 8.3
   short names (C:\PROGRA~1) expanded. Of a path that is not there, the part that is is made so and the rest follows
   as it is written. */
static void long_path(const char* path)
{
	int made = 0;
	if (rooted(path))
	{
		made = snprintf(runner.absolute, sizeof runner.absolute, "%s", path);
	}
	else if (runner.windows && (path[0] == '\\' || path[0] == '/'))
	{
		/* From the root of the current drive. */
		made = snprintf(runner.absolute, sizeof runner.absolute, "%.2s%s", runner.cwd, path);
	}
	else
	{
		const size_t cwd = strlen(runner.cwd);
		const bool ends = cwd != 0 && is_separator(runner.cwd[cwd - 1]);
		const char* separator = ends ? "" : (runner.windows ? "\\" : "/");
		made = snprintf(runner.absolute, sizeof runner.absolute, "%s%s%s", runner.cwd, separator, path);
	}
	if (made <= 0 || (size_t)made >= sizeof runner.absolute)
	{
		(void)snprintf(runner.full, sizeof runner.full, "%s", path);
		return;
	}
	size_t length = (size_t)made;
	for (size_t i = 0; runner.windows && i < length; ++i)
	{
		runner.absolute[i] = (char)(runner.absolute[i] == '/' ? '\\' : runner.absolute[i]);
	}
	if (canonical(dd_string_make((const uint8_t*)runner.absolute, length)))
	{
		return;
	}
	/* The longest part that is there, then the rest. */
	while (length > 0)
	{
		while (length > 0 && !is_separator(runner.absolute[length - 1]))
		{
			--length;
		}
		const size_t tail = length;
		while (length > 1 && is_separator(runner.absolute[length - 1]))
		{
			--length;
		}
		if (length == 0)
		{
			break;
		}
		/* A root keeps its separator: "C:\" and "/". */
		const size_t prefix = length == 2 && runner.absolute[1] == ':' ? 3 : length;
		if (canonical(dd_string_make((const uint8_t*)runner.absolute, prefix)))
		{
			append_lexically(runner.absolute + tail);
			return;
		}
		if (length == 1 || prefix == 3)
		{
			break;
		}
	}
	(void)snprintf(runner.full, sizeof runner.full, "%s", runner.absolute);
}

/* Whether a host path starts with another, compared as the host compares names: without regard to case on Windows. */
static bool starts_with(const char* text, const char* start)
{
	for (; *start != 0; ++text, ++start)
	{
		const bool same = runner.windows ? demu_upper(*text) == demu_upper(*start) : *text == *start;
		if (*text == 0 || !same)
		{
			return false;
		}
	}
	return true;
}

/* A host path under the root, as the DOS path a program sees it by, into out, NUL-terminated: false when it is not
   under it, or does not fit. */
static bool path_on_drive(const char* host_path, dd_slice_u8 out)
{
	if (out.len == 0)
	{
		return false;
	}
	long_path(host_path);
	if (!starts_with(runner.full, runner.root))
	{
		return false;
	}
	const size_t root = strlen(runner.root);
	const char* rest = runner.full + root;
	/* C:\SRC2 is not under C:\SRC. */
	if (root != 0 && runner.root[root - 1] != runner.separator && *rest != 0 && *rest != runner.separator)
	{
		return false;
	}
	while (*rest == runner.separator)
	{
		++rest;
	}
	size_t length = 0;
	const char* lead = "C:\\";
	for (size_t i = 0; lead[i] != 0 && length + 1 < out.len; ++i)
	{
		out.p[length++] = (uint8_t)lead[i];
	}
	for (; *rest != 0; ++rest)
	{
		if (length + 1 >= out.len)
		{
			return false;
		}
		out.p[length++] = (uint8_t)(*rest == runner.separator ? '\\' : demu_upper(*rest));
	}
	out.p[length] = 0;
	return true;
}

/* Whether every part of a DOS path is a name DOS can use: eight characters, an extension of three or none, and no
   spaces. */
static bool nameable_in_dos(const char* path)
{
	const char* p = path + 3; /* past "C:\" */
	while (*p != 0)
	{
		size_t base = 0;
		size_t extension = 0;
		size_t dots = 0;
		bool space = false;
		for (; *p != 0 && *p != '\\'; ++p)
		{
			space = space || *p == ' ';
			if (*p == '.')
			{
				++dots;
			}
			else if (dots == 0)
			{
				++base;
			}
			else
			{
				++extension;
			}
		}
		if (base == 0 || base > 8 || extension > 3 || space || dots > 1)
		{
			return false;
		}
		p += *p == '\\' ? 1 : 0;
	}
	return true;
}

/* What separates the entries of a list in a variable: ';' on Windows, and ':' on POSIX - unless the value is written
   DOS's way, C:\INC;C:\LIB, when it is DOS's own. */
static char list_separator(const char* value)
{
	if (runner.windows)
	{
		return ';';
	}
	return strchr(value, ';') != NULL || strchr(value, '\\') != NULL ? ';' : ':';
}

/* A variable's value with its host paths moved onto drive C:, after the "NAME=" already in runner.variable. A list is
   done entry by entry, and an entry outside the root, or one no DOS program could use, is left out. False when the
   variable does not fit, which no DOS environment could hold either. */
static bool translate(size_t at, const char* value)
{
	const char separator = list_separator(value);
	const size_t start = at;
	for (const char* p = value;;)
	{
		const char* end = strchr(p, separator);
		const size_t length = end != NULL ? (size_t)(end - p) : strlen(p);
		const int made = snprintf(runner.entry, sizeof runner.entry, "%.*s", demu_width(length), p);
		const bool whole = made >= 0 && (size_t)made < sizeof runner.entry;
		const char* kept = p;
		size_t kept_length = length;
		if (whole && host_absolute(runner.entry))
		{
			const bool mapped = path_on_drive(runner.entry, dd_slice_of(runner.mapped, sizeof runner.mapped)) &&
			                    nameable_in_dos(runner.mapped);
			kept = runner.mapped;
			kept_length = mapped ? strlen(runner.mapped) : 0;
		}
		else if (!whole && host_absolute(p))
		{
			kept_length = 0;
		}
		if (kept_length != 0)
		{
			const size_t need = at + (at != start ? 1 : 0) + kept_length + 1;
			if (need > sizeof runner.variable)
			{
				return false;
			}
			if (at != start)
			{
				runner.variable[at++] = ';';
			}
			memcpy(runner.variable + at, kept, kept_length);
			at += kept_length;
			runner.variable[at] = 0;
		}
		if (end == NULL)
		{
			break;
		}
		p = end + 1;
	}
	runner.variable[at] = 0;
	return true;
}

/* ---- The run ------------------------------------------------------------------------------------------------ */

/* The command tail: each argument after a space, quoted if it has one in it, with a backslash before each quote. In
   arena. */
static dd_string command_tail(demu_texts args, dd_arena* arena)
{
	size_t length = 0;
	for (size_t i = 0; i < args.len; ++i)
	{
		length += 3 + 2 * strlen(args.p[i]);
	}
	char* tail = (char*)dd_arena_alloc_uninit(arena, length + 1, 1);
	if (tail == NULL)
	{
		return dd_string_make(NULL, 0);
	}
	size_t at = 0;
	for (size_t i = 0; i < args.len; ++i)
	{
		tail[at++] = ' ';
		const bool quote = strchr(args.p[i], ' ') != NULL;
		if (quote)
		{
			tail[at++] = '"';
		}
		for (const char* p = args.p[i]; *p != 0; ++p)
		{
			if (*p == '"')
			{
				tail[at++] = '\\';
			}
			tail[at++] = *p;
		}
		if (quote)
		{
			tail[at++] = '"';
		}
	}
	tail[at] = 0;
	return dd_string_make((const uint8_t*)tail, at);
}

/* Whether a file is there and is not a folder. */
static bool file_exists(const char* path)
{
	sys_file_info info;
	return sys_path_info(dd_string_cstr(path), &info, NULL) == DD_OK && info.kind != SYS_KIND_DIRECTORY;
}

/* The program, with .COM and then .EXE tried if it was named without one - in either case, where the host's names
   have case - into runner.program. */
static void find_program(const char* name)
{
	(void)snprintf(runner.program, sizeof runner.program, "%s", name);
	size_t separator = 0;
	for (size_t i = 0; name[i] != 0; ++i)
	{
		separator = name[i] == '\\' || name[i] == '/' ? i : separator;
	}
	if (strchr(name + separator, '.') != NULL)
	{
		return;
	}
	static const char* const extensions[] = {".COM", ".com", ".EXE", ".exe"};
	for (size_t i = 0; i < sizeof extensions / sizeof extensions[0]; ++i)
	{
		(void)snprintf(runner.program, sizeof runner.program, "%s%s", name, extensions[i]);
		if (file_exists(runner.program))
		{
			return;
		}
	}
	(void)snprintf(runner.program, sizeof runner.program, "%s.EXE", name);
}

/* The root of the drive the current folder is on: "C:\", a share's "\\server\share\", or "/". */
static void root_of_current(void)
{
	const char* cwd = runner.cwd;
	if (!runner.windows)
	{
		(void)snprintf(runner.drive_root, sizeof runner.drive_root, "/");
		return;
	}
	if (cwd[0] != 0 && cwd[1] == ':')
	{
		(void)snprintf(runner.drive_root, sizeof runner.drive_root, "%.2s\\", cwd);
		return;
	}
	/* \\server\share\: the two separators, the server's name, one more, and the share's name. */
	size_t at = 2;
	for (int part = 0; part < 2; ++part)
	{
		while (cwd[at] != 0 && cwd[at] != '\\' && cwd[at] != '/')
		{
			++at;
		}
		at += cwd[at] != 0 && part == 0 ? 1 : 0;
	}
	(void)snprintf(runner.drive_root, sizeof runner.drive_root, "%.*s\\", demu_width(at), cwd);
}

/* The value of one of the host's environment variables, into runner.value: false when it is not set, or too long. */
static bool host_variable(const char* name, const char** value)
{
	dd_string text;
	if (sys_env_get(dd_string_cstr(name), dd_slice_u8_make(runner.value, sizeof runner.value), &text, NULL, NULL) !=
	    DD_OK)
	{
		return false;
	}
	*value = text.p != NULL ? (const char*)text.p : "";
	return true;
}

/* Adds NAME=VALUE to the environment in arena, NAME in upper case and VALUE's host paths moved onto the drive: from
   assignment's own value after '=', or the host's variable of the name. One with nothing left is not added. False when
   it does not fit. */
static bool add_variable(const char* assignment, dd_arena* arena, dd_string* variables, size_t* count)
{
	const char* equals = strchr(assignment, '=');
	const size_t name_length = equals != NULL ? (size_t)(equals - assignment) : strlen(assignment);
	if (name_length + 2 > sizeof runner.variable)
	{
		return false;
	}
	for (size_t i = 0; i < name_length; ++i)
	{
		runner.variable[i] = demu_upper(assignment[i]);
	}
	runner.variable[name_length] = 0;
	const char* value = NULL;
	if (equals != NULL)
	{
		value = equals + 1;
	}
	else if (!host_variable(runner.variable, &value))
	{
		return true;
	}
	runner.variable[name_length] = '=';
	if (!translate(name_length + 1, value))
	{
		return false;
	}
	if (runner.variable[name_length + 1] == 0)
	{
		return true;
	}
	const dd_string copy = dd_arena_string(arena, dd_string_cstr(runner.variable));
	if (copy.p == NULL)
	{
		return false;
	}
	variables[(*count)++] = copy;
	return true;
}

/* What -e asked for, and the options the run takes. */
typedef struct runner_options
{
	demu_texts extra;
	dos_cpu_model model;
	bool shell;
} runner_options;

/* Runs the machine to the program's end: its exit code, or 1 when the emulator stopped it. */
static uint8_t run_machine(dos_machine* m, const dos_host* table, const runner_options* o, dd_view_string environment,
                           dd_view_u8 image, dd_string tail)
{
	char line[DEMU_PATH_MAX + 320];
	dos_machine_set_host(m, table);
	dos_machine_set_cpu_model(m, o->model);
	dos_machine_set_dos_version(m, (uint8_t)(o->shell ? 4 : 3), (uint8_t)(o->shell ? 0 : 20));
	if (dos_machine_set_environment(m, environment) != DD_OK)
	{
		complain("demu: the environment is too big\n");
		return 1;
	}
	if (dos_machine_set_current_directory(m, dd_string_cstr(runner.dos_cwd)) != DD_OK)
	{
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "demu: cannot make %s the current directory%s\n", runner.dos_cwd,
		                    strlen(runner.dos_cwd) >= DOS_DIRECTORY_MAX
		                        ? ", longer than DOS allows: give -r a folder nearer to it"
		                        : ""));
		return 1;
	}
	if (dos_machine_load_program(m, image, dd_string_cstr(runner.dos_program), tail, NULL) != DD_OK)
	{
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "demu: %s: %s\n", runner.program, dos_machine_error(m)->text));
		return 1;
	}
	dos_machine_set_render_enabled(m, false);
	dos_machine_set_trace(m, runner.verbose);
	while (!dos_machine_exited(m))
	{
		(void)dos_machine_exec(m, RUN_SLICE);
	}
	if (dos_machine_faulted(m))
	{
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "demu: %s\n", dos_machine_error(m)->text));
		return 1;
	}
	return dos_machine_exit_code(m);
}

/* The environment a build tool reads - COMSPEC, the variables passed names in its order, then the extras - with every
   host path moved onto drive C:, into arena. */
static bool environment_of(const runner_options* o, dd_arena* arena, dd_view_string* out)
{
	static const char* const passed[] = {"PATH", "INCLUDE", "LIB", "INIT", "TMP", "TEMP", "COUNTRY"};
	dd_string* variables = (dd_string*)dd_arena_array(arena, RUNNER_VARIABLES + o->extra.len, sizeof(dd_string),
	                                                  _Alignof(dd_string));
	if (variables == NULL)
	{
		return false;
	}
	size_t count = 0;
	variables[count++] = dd_string_cstr("COMSPEC=C:\\COMMAND.COM");
	for (size_t i = 0; i < sizeof passed / sizeof passed[0]; ++i)
	{
		if (!add_variable(passed[i], arena, variables, &count))
		{
			return false;
		}
	}
	for (size_t i = 0; i < o->extra.len; ++i)
	{
		if (!add_variable(o->extra.p[i], arena, variables, &count))
		{
			return false;
		}
	}
	*out = (dd_view_string){variables, count};
	return true;
}

/* Everything after the drive: the program's DOS path, its tail and LIB, the image, the environment and the machine. */
static uint8_t run_on_drive(const runner_options* o, demu_texts program_args, const dos_host* table, dd_arena* arena)
{
	char line[3 * DEMU_PATH_MAX];
	if (!path_on_drive(runner.program, dd_slice_of(runner.dos_program, sizeof runner.dos_program)) ||
	    !path_on_drive(runner.cwd, dd_slice_of(runner.dos_cwd, sizeof runner.dos_cwd)))
	{
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "demu: %s and the current directory have to be inside %s\n",
		                    runner.program, runner.root));
		return 1;
	}
	const dd_string tail = command_tail(program_args, arena);
	if (arena->failed)
	{
		complain("demu: no memory for the command line\n");
		return 1;
	}

	/* LIB stands in for itself here too, so that "demu LIB.EXE ..." works. */
	const char* file = strrchr(runner.dos_program, '\\');
	file = file != NULL ? file + 1 : runner.dos_program;
	size_t base = 0;
	while (file[base] != 0 && file[base] != '.' && base < 15)
	{
		++base;
	}
	uint8_t code = 0;
	if (table->run_native(table->ctx, dd_string_make((const uint8_t*)file, base), tail, dd_string_cstr(runner.dos_cwd),
	                      &code) == DD_OK)
	{
		return code;
	}

	dd_slice_u8 image;
	if (!demu_read_file(runner.program, runner.alloc, &image))
	{
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "demu: cannot read %s\n", runner.program));
		return 1;
	}
	dd_view_string environment;
	dos_machine* m = NULL;
	if (!environment_of(o, arena, &environment))
	{
		complain("demu: the environment is too big\n");
		code = 1;
	}
	else if ((m = demu_machine_create(runner.alloc)) == NULL)
	{
		complain("demu: cannot allocate the machine\n");
		code = 1;
	}
	else
	{
		code = run_machine(m, table, o, environment, dd_slice_u8_view(image), tail);
	}
	dos_machine_destroy(m, runner.alloc);
	dd_free(runner.alloc, image.p, image.len);
	return code;
}

void demu_runner_usage(void)
{
	demu_write(SYS_STREAM_OUT,
	           dd_string_cstr("Running a program:\n"
	                          "  demu [options] <program> [arguments]\n"
	                          "      runs a DOS program to its end with its console on this one, and\n"
	                          "      returns its exit code\n\n"
	                          "  -r <dir>        the host directory that is drive C: (default: the root of\n"
	                          "                  the current drive); not a security sandbox\n"
	                          "  -e <name>[=<v>] pass one more environment variable; PATH, INCLUDE, LIB,\n"
	                          "                  INIT, TMP, TEMP and COUNTRY are passed already\n"
	                          "  -cpu <model>    8086-strict (default), 8086, 186 or 386\n"
	                          "  -shell          report DOS 4.00 rather than 3.20, for COMMAND.COM\n"
	                          "  -v              report DOS calls and file opens on stderr\n"
	                          "  -d              describe the executable and exit\n"));
}

/* Reads the options before the program into o, root and dump: the index of the program, or args.len when there is
   none. False, having said why, for one it does not know. */
static bool parse_options(demu_texts args, runner_options* o, const char** extra, const char** root, bool* dump,
                          size_t* program)
{
	char line[DEMU_PATH_MAX + 64];
	size_t extras = 0;
	size_t i = 0;
	for (; i < args.len && args.p[i][0] == '-'; ++i)
	{
		const char* option = args.p[i];
		const bool value = i + 1 < args.len;
		if (is(option, "--"))
		{
			++i;
			break;
		}
		if (is(option, "-v"))
		{
			runner.verbose = true;
		}
		else if (is(option, "-d"))
		{
			*dump = true;
		}
		else if (is(option, "-shell"))
		{
			o->shell = true;
		}
		else if (is(option, "-r") && value)
		{
			*root = args.p[++i];
		}
		else if (is(option, "-e") && value)
		{
			extra[extras++] = args.p[++i];
		}
		else if (is(option, "-cpu") && value)
		{
			const char* name = args.p[++i];
			if (is(name, "8086-strict"))
			{
				o->model = DOS_CPU_I8086_STRICT;
			}
			else if (is(name, "8086") || is(name, "8088"))
			{
				o->model = DOS_CPU_I8086;
			}
			else if (is(name, "186"))
			{
				o->model = DOS_CPU_I80186;
			}
			else if (is(name, "386"))
			{
				o->model = DOS_CPU_I386;
			}
			else
			{
				demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
				           snprintf(line, sizeof line, "demu: unknown processor %s\n", name));
				return false;
			}
		}
		else
		{
			demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "demu: unknown option %s\n\n", option));
			demu_runner_usage();
			return false;
		}
	}
	o->extra = (demu_texts){extra, extras};
	*program = i;
	return true;
}

/* With the drive made: its root, the terminal, and the run. */
static uint8_t run_with_drive(const runner_options* o, demu_texts program_args, const char* root, dd_arena* arena)
{
	char line[2 * DEMU_PATH_MAX];
	if (dos_folder_host_set_root(runner.drive, dd_string_cstr(root)) != DD_OK)
	{
		demu_print(SYS_STREAM_ERR, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "demu: cannot use %s as drive C:\n", root));
		return 1;
	}
	long_path(demu_chars(dos_folder_host_root(runner.drive)));
	(void)snprintf(runner.root, sizeof runner.root, "%s", runner.full);
	dos_folder_host_set_owner(runner.drive, &runner);
	dos_folder_host_set_verbose(runner.drive, runner.verbose);
	dos_folder_host_set_log(runner.drive, runner_log);
	const dos_host table = runner_table(runner.drive);
	demu_terminal_open();
	const uint8_t code = run_on_drive(o, program_args, &table, arena);
	demu_terminal_close();
	return code;
}

uint8_t demu_run_dos_program(demu_texts args, const dd_allocator* alloc)
{
	memset(&runner, 0, sizeof runner);
	runner.alloc = alloc;
	runner.windows = demu_windows_paths();
	runner.separator = (char)(runner.windows ? '\\' : '/');

	dd_arena arena;
	dd_arena_init_growable(&arena, alloc, 0);
	const char** extra = (const char**)dd_arena_array(&arena, args.len != 0 ? args.len : 1, sizeof(char*),
	                                                  _Alignof(char*));
	if (extra == NULL)
	{
		dd_arena_free(&arena);
		complain("demu: no memory for the command line\n");
		return 1;
	}
	runner_options o;
	memset(&o, 0, sizeof o);
	o.model = DOS_CPU_I8086_STRICT;
	const char* root = NULL;
	bool dump = false;
	size_t program = 0;
	uint8_t code = 1;
	if (!parse_options(args, &o, extra, &root, &dump, &program))
	{
		code = 1;
	}
	else if (program >= args.len)
	{
		demu_runner_usage();
		code = 1;
	}
	else
	{
		find_program(args.p[program]);
		dd_string cwd;
		if (dump)
		{
			code = demu_show_info(runner.program, alloc);
		}
		else if (sys_folder_path(SYS_FOLDER_CURRENT, dd_slice_u8_make(runner.canonical, sizeof runner.canonical), &cwd,
		                         NULL) != DD_OK ||
		         snprintf(runner.cwd, sizeof runner.cwd, "%.*s", demu_width(cwd.len), demu_chars(cwd)) <= 0)
		{
			complain("demu: cannot find the current directory\n");
		}
		else if ((runner.drive = demu_folder_create(alloc)) == NULL)
		{
			complain("demu: cannot allocate drive C:\n");
		}
		else
		{
			if (root == NULL)
			{
				root_of_current();
				root = runner.drive_root;
			}
			code = run_with_drive(&o, demu_texts_from(args, program + 1), root, &arena);
			dos_folder_host_destroy(runner.drive, alloc);
			runner.drive = NULL;
		}
	}
	dd_arena_free(&arena);
	return code;
}
