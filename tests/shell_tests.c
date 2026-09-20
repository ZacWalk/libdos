/* libdos by Zac Walker
 *
 * The built-in command interpreter: its commands and line editing, and programs started from its prompt - one that
 * prints and returns an exit code, one that keeps all its memory, one that will not load, one that reads its command
 * tail - and the host starting one by name or by image. */

#include "machine-state.h"

#include "fake_host.h"
#include "libdos/debug.h"
#include "suites.h"
#include "support.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* mov ah,9 / mov dx,010Ch / int 21h / mov ax,4C05h / int 21h / "HELLO$" */
// clang-format off
static const uint8_t hello_com[] = {
	0xb4, 0x09, 0xba, 0x0c, 0x01, 0xcd, 0x21, 0xb8, 0x05, 0x4c, 0xcd, 0x21,
	'H', 'E', 'L', 'L', 'O', '$'
};
// clang-format on

/* Types text at the prompt, a frame for the shell to take it. */
static void type_line(dos_machine* m, const char* text)
{
	dos_test_type(m, text);
	dos_test_frames(m, 1);
}

static void test_builtins(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_machine_start_shell(m);
	DD_EXPECT(t, dos_machine_shell_active(m));
	DD_EXPECT(t, !dos_machine_program_running(m));

	type_line(m, "ver\r");
	DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "DOS 5.00")); /* a built-in command runs */

	type_line(m, "nosuchthing\r");
	const dd_string screen = dos_test_screen(t, m);
	DD_EXPECT(t, dos_test_contains(screen, "Bad command")); /* an unknown command is reported */
	DD_EXPECT(t, dos_test_contains(screen, "C:\\>"));       /* and the prompt comes back */

	/* Backspace edits the line rather than reaching the command. */
	type_line(m, "verx\b\r");
	DD_EXPECT_EQ_U64(t, 2, dos_test_count(dos_test_screen(t, m), "DOS 5.00"));
	dos_test_machine_free(t, m);
}

/* A machine on host's drive that has typed typed at its prompt and run for 30 frames: null when it cannot be made. */
static dos_machine* run_from_prompt(dd_test* t, dos_fake_host* host, const char* typed)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return NULL;
	}
	const dos_host table = dos_fake_host_table(host);
	dos_machine_set_host(m, &table);
	dos_machine_start_shell(m);
	dos_test_type(m, typed);
	dos_test_frames(m, 30);
	return m;
}

/* Whether the machine is back at its prompt. */
static bool at_prompt(const dos_machine* m)
{
	return dos_machine_shell_active(m) && !dos_machine_program_running(m);
}

static void test_program_from_prompt(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	if (host == NULL)
	{
		return;
	}
	DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\HELLO.COM", dd_view_of(hello_com, sizeof hello_com)));
	dos_machine* m = run_from_prompt(t, host, "hello\r");
	if (m != NULL)
	{
		DD_EXPECT(t, at_prompt(m)); /* a program run from the prompt returns to it */
		const dd_string screen = dos_test_screen(t, m);
		DD_EXPECT(t, dos_test_contains(screen, "HELLO"));       /* its output is still on the screen */
		DD_EXPECT(t, dos_test_contains(screen, "exit code 5")); /* and the exit code is reported */
		DD_EXPECT_EQ_U64(t, 0, dos_machine_program_name(m).len);
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* A .COM is given every free paragraph and this one keeps them all; once it ends, the prompt - and MEM - has them
   back. */
static void test_program_memory(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (host != NULL && m != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\HELLO.COM", dd_view_of(hello_com, sizeof hello_com)));
		const dos_host table = dos_fake_host_table(host);
		dos_machine_set_host(m, &table);
		dos_machine_start_shell(m);
		uint16_t before = 0;
		uint16_t after = 0;
		(void)dos_alloc(m, 0xffff, &before);
		dos_test_type(m, "hello\r");
		dos_test_frames(m, 30);
		(void)dos_alloc(m, 0xffff, &after);
		DD_EXPECT_EQ_U64(t, 5, dos_machine_exit_code(m));
		DD_EXPECT(t, before > 0);
		DD_EXPECT_EQ_U64(t, before, after);
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

static void test_program_refused(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	if (host == NULL)
	{
		return;
	}
	static const uint8_t tiny[] = {0x90};
	DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\TINY.COM", dd_view_of(tiny, sizeof tiny)));
	dos_machine* m = run_from_prompt(t, host, "tiny\r");
	if (m != NULL)
	{
		DD_EXPECT(t, at_prompt(m)); /* a program that will not load leaves the prompt */
		const dd_string screen = dos_test_screen(t, m);
		DD_EXPECT(t, dos_test_contains(screen, "too small"));   /* the reason it would not load is shown */
		DD_EXPECT(t, !dos_test_contains(screen, "C:\\>C:\\>")); /* the prompt is shown once */
		DD_EXPECT(t, !dos_test_contains(screen, "Type HELP"));  /* the banner is not shown again */
		DD_EXPECT_STATUS(t, DD_MALFORMED, dos_machine_run_program(m, dos_test_str("tiny"), dos_test_str("")));
		DD_EXPECT_STATUS(t, DD_MALFORMED, dos_machine_error(m)->status);
		DD_EXPECT(t, at_prompt(m));
		DD_EXPECT_STATUS(t, DD_MALFORMED,
		                 dos_machine_run_image(m, dd_view_of(tiny, sizeof tiny), dos_test_str("C:\\TINY.COM"),
		                                       dos_test_str("")));
		DD_EXPECT(t, at_prompt(m));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

static dd_status shortened_program(void* ctx, uint32_t handle, dd_slice_u8 buffer, size_t* got)
{
	const dos_host table = dos_fake_host_table(ctx);
	uint32_t position = 0;
	const dd_status status = table.file_seek(ctx, handle, 0, DOS_SEEK_CURRENT, &position);
	if (status != DD_OK)
	{
		return status;
	}
	*got = 0;
	return position != 0 ? DD_OK
	                     : table.file_read(ctx, handle, dd_slice_of(buffer.p, buffer.len < 5 ? buffer.len : 5), got);
}

static void test_short_read(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (host != NULL && m != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\HELLO.COM", dd_view_of(hello_com, sizeof hello_com)));
		dos_host table = dos_fake_host_table(host);
		table.file_read = shortened_program;
		dos_machine_set_host(m, &table);
		dos_machine_start_shell(m);
		DD_EXPECT_STATUS(t, DD_TRUNCATED, dos_machine_run_program(m, dos_test_str("hello"), dos_test_str("")));
		DD_EXPECT(t, at_prompt(m));
		DD_EXPECT_EQ_U64(t, 0, dos_fake_host_open_files(host));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* A program run from the prompt gets its command line. It writes its own command tail to stdout: mov ah,40h /
   mov bx,1 / mov cl,[0080h] / mov ch,0 / mov dx,0081h / int 21h / mov ax,4C00h / int 21h. */
static void test_program_arguments(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	if (host == NULL)
	{
		return;
	}
	static const uint8_t args[] = {0xb4, 0x40, 0xbb, 0x01, 0x00, 0x8a, 0x0e, 0x80, 0x00, 0xb5, 0x00,
	                               0xba, 0x81, 0x00, 0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21};
	DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\ARGS.COM", dd_view_of(args, sizeof args)));
	dos_machine* m = run_from_prompt(t, host, "args one two\r");
	if (m != NULL)
	{
		DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "one two"));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* The host starting a program as typing its name would, and from an image it read itself. */
static void test_run_program(dd_test* t)
{
	dos_fake_host* host = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (host != NULL && m != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\HELLO.COM", dd_view_of(hello_com, sizeof hello_com)));
		const dos_host table = dos_fake_host_table(host);
		dos_machine_set_host(m, &table);
		dos_machine_start_shell(m);
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, dos_machine_run_program(m, dos_test_str("nosuch"), dos_test_str("")));
		DD_EXPECT(t, at_prompt(m));

		DD_EXPECT_OK(t, dos_machine_run_program(m, dos_test_str("hello"), dos_test_str("")));
		DD_EXPECT(t, dos_machine_program_running(m));
		DD_EXPECT_STR(t, "HELLO.COM", dos_machine_program_name(m));
		dos_test_frames(m, 30);
		DD_EXPECT(t, at_prompt(m));
		DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "exit code 5"));

		DD_EXPECT_OK(t, dos_machine_run_image(m, dd_view_of(hello_com, sizeof hello_com), dos_test_str("C:\\HI.COM"),
		                                      dos_test_str("")));
		DD_EXPECT_STR(t, "HI.COM", dos_machine_program_name(m));
		dos_test_frames(m, 30);
		DD_EXPECT(t, at_prompt(m));
		DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "HELLO"));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(host);
}

/* MEM and the debugger walk the whole chain: with more blocks than any fixed count, both still count all the free
   memory left, and MEM's line is the debugger's. */
static void test_mem_chain(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_machine_start_shell(m);
	dos_debug_state before;
	dos_debug_capture(m, &before);
	uint16_t largest = 0;
	for (uint32_t i = 0; i < 300; ++i)
	{
		(void)dos_alloc(m, 0, &largest); /* each costs a paragraph for its control block */
	}
	dos_debug_state after;
	dos_debug_capture(m, &after);
	DD_EXPECT_EQ_U64(t, (uint16_t)(before.free_paragraphs - 300), after.free_paragraphs);
	char expected[96];
	(void)snprintf(expected, sizeof expected, "%6" PRIu32 " bytes free, largest block %" PRIu32 " bytes",
	               (uint32_t)after.free_paragraphs * 16, (uint32_t)after.largest_block * 16);
	type_line(m, "mem\r");
	DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), expected));
	dos_test_machine_free(t, m);
}

static const dd_test_case cases[] = {
	{"builtins", test_builtins},
	{"program_from_prompt", test_program_from_prompt},
	{"program_memory", test_program_memory},
	{"program_refused", test_program_refused},
	{"short_read", test_short_read},
	{"program_arguments", test_program_arguments},
	{"run_program", test_run_program},
	{"mem_chain", test_mem_chain},
};

const dd_test_suite dos_shell_suite = {"shell", cases, sizeof cases / sizeof cases[0]};
