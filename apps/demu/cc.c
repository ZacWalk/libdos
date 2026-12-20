/* libdos by Zac Walker
 *
 * demu --cc and --ccbench: the compiler's options, the program --cc writes, and the run --ccbench measures - the size
 * of what ddc made and the work it does to run to its end, which the host-side --bench cannot see. The program runs
 * from memory with an empty folder of its own as its drive, removed afterwards, so nothing is left behind. The call
 * into ddc is cc_ddc.c's. */

#include "demu.h"

#include "libdesktop/sys/path.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

enum
{
	/* The frames --ccbench gives a program to finish: ten minutes of emulated time. */
	BENCH_FRAMES = 36000,
	/* The names it tries for its folder before it gives up. */
	FOLDER_ATTEMPTS = 100
};

/* The paths a --cc or --ccbench command makes, too large for a frame. */
typedef struct cc_state
{
	char target[DEMU_PATH_MAX];
	char folder[DEMU_PATH_MAX];
	uint8_t temp[DEMU_PATH_MAX];
} cc_state;

static cc_state cc;

static bool is(const char* text, const char* literal)
{
	return strcmp(text, literal) == 0;
}

static void say(sys_stream stream, const char* text)
{
	demu_write(stream, dd_string_cstr(text));
}

static bool has_exe_extension(const char* path)
{
	if (path == NULL)
	{
		return false;
	}
	const size_t length = strlen(path);
	return length >= 4 && path[length - 4] == '.' && demu_same_text(path + length - 4, ".exe");
}

/* Reads the command's arguments. Anything that is not an option is another source; false, having said why, for one it
   does not know. The lists go into lists, three times as many entries as there are arguments. */
static bool parse_request(demu_texts args, bool writes, const char** lists, demu_cc_request* request)
{
	char line[DEMU_PATH_MAX + 80];
	const size_t n = args.len;
	const char** sources = lists;
	const char** includes = sources + n;
	const char** defines = includes + n;
	size_t source_count = 0;
	size_t include_count = 0;
	size_t define_count = 0;
	memset(request, 0, sizeof *request);
	request->cpu = DEMU_CC_8086;
	request->format = DEMU_CC_COM;
	request->optimisation = 2;
	for (size_t i = 0; i < n; ++i)
	{
		const char* argument = args.p[i];
		const bool has_value = i + 1 < n;
		if (argument[0] != '-')
		{
			sources[source_count++] = argument;
		}
		else if (writes && is(argument, "-o") && has_value)
		{
			request->output = args.p[++i];
		}
		else if (is(argument, "-I") && has_value)
		{
			includes[include_count++] = args.p[++i];
		}
		else if (strncmp(argument, "-I", 2) == 0 && argument[2] != 0)
		{
			includes[include_count++] = argument + 2;
		}
		else if (is(argument, "-D") && has_value)
		{
			defines[define_count++] = args.p[++i];
		}
		else if (strncmp(argument, "-D", 2) == 0 && argument[2] != 0)
		{
			defines[define_count++] = argument + 2;
		}
		else if (strncmp(argument, "-O", 2) == 0 && argument[2] >= '0' && argument[2] <= '3' && argument[3] == 0)
		{
			request->optimisation = argument[2] - '0';
		}
		else if (is(argument, "--cpu") && has_value)
		{
			const char* name = args.p[++i];
			if (!is(name, "8086") && !is(name, "386"))
			{
				demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
				           snprintf(line, sizeof line, "--cpu is 8086 or 386, not %s\n", name));
				return false;
			}
			request->cpu = is(name, "386") ? DEMU_CC_386 : DEMU_CC_8086;
		}
		else if (is(argument, "--format") && has_value)
		{
			const char* name = args.p[++i];
			if (!demu_same_text(name, "com") && !demu_same_text(name, "exe"))
			{
				demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
				           snprintf(line, sizeof line, "--format is com or exe, not %s\n", name));
				return false;
			}
			request->format = demu_same_text(name, "exe") ? DEMU_CC_EXE : DEMU_CC_COM;
			request->format_explicit = true;
		}
		else if (is(argument, "--stack") && has_value)
		{
			request->stack = demu_atoi(args.p[++i]);
			if (request->stack < 256 || request->stack > 61440)
			{
				say(SYS_STREAM_OUT, "--stack is from 256 to 61440 bytes\n");
				return false;
			}
		}
		else if (writes && is(argument, "--map"))
		{
			request->map = true;
		}
		else
		{
			demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
			           snprintf(line, sizeof line, "Unknown option %s; demu with no arguments lists them\n", argument));
			return false;
		}
	}
	request->sources = (demu_texts){sources, source_count};
	request->includes = (demu_texts){includes, include_count};
	request->defines = (demu_texts){defines, define_count};
	if (!request->format_explicit && has_exe_extension(request->output))
	{
		request->format = DEMU_CC_EXE;
	}
	if (source_count != 0)
	{
		return true;
	}
	say(SYS_STREAM_OUT, "No C source to compile\n");
	return false;
}

/* Where --cc writes the program: -o, or the first source with .COM or .EXE in place of its extension. */
static void target_of(const demu_cc_request* request)
{
	if (request->output != NULL)
	{
		(void)snprintf(cc.target, sizeof cc.target, "%s", request->output);
		return;
	}
	const char* extension = request->format == DEMU_CC_EXE ? ".EXE" : ".COM";
	(void)snprintf(cc.target, sizeof cc.target, "%s", request->sources.p[0]);
	size_t leaf = 0;
	size_t length = strlen(cc.target);
	for (size_t i = 0; i < length; ++i)
	{
		if (cc.target[i] == '\\' || cc.target[i] == '/')
		{
			leaf = i + 1;
		}
	}
	size_t dot = length;
	for (size_t i = leaf; i < length; ++i)
	{
		if (cc.target[i] == '.')
		{
			dot = i;
		}
	}
	/* A name that starts with its only dot, ".c", has the extension added rather than put in its place. */
	const size_t at = dot != length && dot != leaf ? dot : length;
	(void)snprintf(cc.target + at, sizeof cc.target - at, "%s", extension);
}

static uint8_t compile_command(const demu_cc_request* request, const dd_allocator* alloc)
{
	char line[DEMU_PATH_MAX + 32];
	dd_slice_u8 image;
	if (!demu_cc_compile(request, alloc, &image))
	{
		return 1;
	}
	target_of(request);
	const bool written = demu_write_file(cc.target, dd_slice_u8_view(image));
	dd_free(alloc, image.p, image.len);
	if (!written)
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "Cannot write %s\n", cc.target));
		return 1;
	}
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line), snprintf(line, sizeof line, "Wrote %s\n", cc.target));
	return 0;
}

/* A folder of the host's own under its temporary folder, made for one run, into cc.folder: false when none can be
   made. */
static bool make_folder(void)
{
	dd_string temp;
	if (sys_folder_path(SYS_FOLDER_TEMP, dd_slice_u8_make(cc.temp, sizeof cc.temp), &temp, NULL) != DD_OK ||
	    temp.len == 0)
	{
		return false;
	}
	size_t length = temp.len;
	while (length > 1 && (temp.p[length - 1] == '/' || temp.p[length - 1] == '\\'))
	{
		--length;
	}
	const char separator = (char)(demu_windows_paths() ? '\\' : '/');
	const uint64_t stamp = sys_monotonic_ns();
	for (uint32_t attempt = 0; attempt < FOLDER_ATTEMPTS; ++attempt)
	{
		const int made = snprintf(cc.folder, sizeof cc.folder, "%.*s%clibdos-host-%" PRIu64 "-%" PRIu32,
		                          demu_width(length), demu_chars(temp), separator, stamp, attempt);
		if (made > 0 && (size_t)made < sizeof cc.folder && sys_dir_create(dd_string_cstr(cc.folder), NULL) == DD_OK)
		{
			return true;
		}
	}
	return false;
}

/* Removes cc.folder and whatever the program left in it. */
static void remove_folder(const dd_allocator* alloc)
{
	dd_arena scratch;
	dd_arena_init_growable(&scratch, alloc, 0);
	const dd_string folder = dd_string_cstr(cc.folder);
	sys_transfer_result result;
	memset(&result, 0, sizeof result);
	/* What would not go is left for the system's own cleaning of its temporary folder. */
	(void)sys_delete_items((dd_view_string){&folder, 1}, SYS_DELETE_PERMANENT, NULL, &scratch, &result, NULL);
	dd_arena_free(&scratch);
}

/* Runs the program to its end, and reports what it cost. */
static uint8_t bench_program(dos_machine* m, dos_folder_host* host, const demu_cc_request* request, dd_view_u8 image)
{
	char line[512];
	if (dos_folder_host_set_root(host, dd_string_cstr(cc.folder)) != DD_OK)
	{
		say(SYS_STREAM_OUT, "Cannot make a folder for the program's drive\n");
		return 1;
	}
	const dos_host table = dos_folder_host_table(host);
	dos_machine_set_host(m, &table);
	const char* name = request->format == DEMU_CC_EXE ? "C:\\CCBENCH.EXE" : "C:\\CCBENCH.COM";
	if (dos_machine_load_program(m, image, dd_string_cstr(name), dd_string_cstr(""), NULL) != DD_OK)
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "%s\n", dos_machine_error(m)->text));
		return 1;
	}
	dos_machine_set_render_enabled(m, false);
	const uint64_t started = sys_monotonic_ns();
	for (int32_t frame = 0; frame < BENCH_FRAMES && !dos_machine_exited(m); ++frame)
	{
		(void)dos_machine_exec(m, dos_machine_cycles_per_frame(m));
	}
	const double elapsed = (double)(sys_monotonic_ns() - started) / 1e6;
	if (!dos_machine_exited(m))
	{
		say(SYS_STREAM_OUT, "The benchmark did not finish\n");
		return 1;
	}
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "exit code %" PRIu32 ", %" PRIu64 " instructions, %" PRIu64 " cycles\n",
	                    (uint32_t)dos_machine_exit_code(m), dos_machine_instructions(m), dos_machine_cycles(m)));
	demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
	           snprintf(line, sizeof line, "emulated in %.3f ms\n", elapsed));
	if (dos_machine_error(m)->text[0] != 0)
	{
		demu_print(SYS_STREAM_OUT, dd_view_of(line, sizeof line),
		           snprintf(line, sizeof line, "first problem: %s\n", dos_machine_error(m)->text));
	}
	return 0;
}

static uint8_t bench_command(const demu_cc_request* request, const dd_allocator* alloc)
{
	dd_slice_u8 image;
	if (!demu_cc_compile(request, alloc, &image))
	{
		return 1;
	}
	uint8_t code = 1;
	const bool made = make_folder();
	dos_folder_host* host = made ? demu_folder_create(alloc) : NULL;
	dos_machine* m = host != NULL ? demu_machine_create(alloc) : NULL;
	if (!made || host == NULL)
	{
		say(SYS_STREAM_OUT, "Cannot make a folder for the program's drive\n");
	}
	else if (m == NULL)
	{
		say(SYS_STREAM_OUT, "demu: cannot allocate the machine\n");
	}
	else
	{
		code = bench_program(m, host, request, dd_slice_u8_view(image));
	}
	dos_machine_destroy(m, alloc);
	dos_folder_host_destroy(host, alloc);
	if (made)
	{
		remove_folder(alloc);
	}
	dd_free(alloc, image.p, image.len);
	return code;
}

uint8_t demu_cc_command(demu_texts args, bool writes, const dd_allocator* alloc)
{
	/* Three lists of as many entries as there are arguments: the sources, the include folders and the definitions. */
	size_t bytes = 0;
	if (!dd_mul_size(args.len != 0 ? args.len : 1, 3 * sizeof(const char*), &bytes))
	{
		say(SYS_STREAM_ERR, "demu: no memory for the command line\n");
		return 1;
	}
	const char** lists = dd_alloc(alloc, bytes);
	if (lists == NULL)
	{
		say(SYS_STREAM_ERR, "demu: no memory for the command line\n");
		return 1;
	}
	demu_cc_request request;
	uint8_t code = 1;
	if (parse_request(args, writes, lists, &request))
	{
		code = writes ? compile_command(&request, alloc) : bench_command(&request, alloc);
	}
	dd_free(alloc, lists, bytes);
	return code;
}
