/* libdos by Zac Walker
 *
 * The host table: what the emulator does for each optional entry a host leaves null, the copy it makes through the
 * required ones, a machine with no host or a host taken away, and the console, trace and INT 10h text a host takes
 * from a running program. The fake drive stands in for a host throughout. */

#include "libdos/host.h"

#include "host-calls.h"

#include "fake_host.h"
#include "suites.h"
#include "support.h"

#include <string.h>

/* The fake's table with every optional entry left null. */
static dos_host required_only(dos_fake_host* h)
{
	dos_host table = dos_fake_host_table(h);
	table.file_truncate = NULL;
	table.file_copy = NULL;
	table.console_write = NULL;
	table.console_read = NULL;
	table.console_ready = NULL;
	table.console_is_device = NULL;
	table.run_native = NULL;
	table.trace = NULL;
	table.video_text = NULL;
	return table;
}

static void test_optional_entries(dd_test* t)
{
	dos_fake_host* fake = dos_fake_host_create(t);
	if (fake == NULL)
	{
		return;
	}
	const dos_host table = required_only(fake);
	DD_EXPECT(t, dos_host_present(&table));
	uint32_t handle = 0;
	DD_EXPECT_OK(t, table.file_create(table.ctx, dos_test_str("C:\\A.TXT"), 0, &handle));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, dos_host_truncate(&table, handle)); /* the file is left as it is */
	table.file_close(table.ctx, handle);
	static const uint8_t text[] = {'h', 'i'};
	DD_EXPECT(t, !dos_host_console_write(&table, 1, dd_view_of(text, sizeof text))); /* the screen's */
	uint8_t buffer[4];
	size_t got = 9;
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, dos_host_console_read(&table, dd_slice_u8_make(buffer, sizeof buffer), &got));
	DD_EXPECT_EQ_U64(t, 0, got);
	DD_EXPECT(t, !dos_host_console_owned(&table) && !dos_host_console_ready(&table));
	DD_EXPECT(t, dos_host_console_is_device(&table, 0) && dos_host_console_is_device(&table, 1));
	uint8_t code = 0;
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 dos_host_run_native(&table, dos_test_str("TOOL"), dos_test_str(""), dos_test_str("C:\\"), &code));
	dos_host_trace(&table, dos_test_str("nothing"));
	dos_host_video_text(&table, 'x');

	/* The same calls reach a host that has the entries. */
	const dos_host full = dos_fake_host_table(fake);
	DD_EXPECT(t, !dos_host_console_owned(&full));
	dos_fake_host_take_console(fake, true);
	DD_EXPECT(t, dos_host_console_owned(&full));
	DD_EXPECT(t, dos_host_console_write(&full, 1, dd_view_of(text, sizeof text)));
	DD_EXPECT_STR(t, "hi", dos_fake_host_console(fake));
	dos_fake_host_set_terminal(fake, false);
	DD_EXPECT(t, !dos_host_console_is_device(&full, 1));
	DD_EXPECT(t, dos_fake_host_add_native(fake, "TOOL", 9));
	DD_EXPECT_OK(t,
	             dos_host_run_native(&full, dos_test_str("TOOL"), dos_test_str(" a b"), dos_test_str("C:\\"), &code));
	DD_EXPECT_EQ_U64(t, 9, code);
	DD_EXPECT_STR(t, " a b", dos_fake_host_native_tail(fake));
	dos_host_video_text(&full, 'x');
	DD_EXPECT_STR(t, "x", dos_fake_host_video(fake));

	/* A table with no file_open is no host. */
	dos_host none;
	memset(&none, 0, sizeof none);
	DD_EXPECT(t, !dos_host_present(&none) && !dos_host_console_owned(&none));
	dos_fake_host_destroy(fake);
}

/* A host's copy entry when it has one... */
static uint32_t copies_asked;

static dd_status counted_copy(void* ctx, dd_string from, dd_string to)
{
	(void)ctx;
	(void)from;
	(void)to;
	++copies_asked;
	return DD_OK;
}

/* ...and otherwise a copy through file_open, file_create, file_read and file_write, which reads past one buffer. */
static void test_copy_fallback(dd_test* t)
{
	dos_fake_host* fake = dos_fake_host_create(t);
	if (fake == NULL)
	{
		return;
	}
	static uint8_t data[10000];
	for (size_t i = 0; i < sizeof data; ++i)
	{
		data[i] = (uint8_t)(i * 31 + 7);
	}
	DD_EXPECT(t, dos_fake_host_add_file(fake, "C:\\A.DAT", dd_view_of(data, sizeof data)));
	dos_host table = required_only(fake);
	DD_EXPECT_OK(t, dos_host_copy_file(&table, dos_test_str("C:\\A.DAT"), dos_test_str("C:\\B.DAT")));
	DD_EXPECT_BYTES(t, dd_view_of(data, sizeof data), dos_fake_host_file(fake, "C:\\B.DAT"));
	DD_EXPECT_EQ_U64(t, 0, dos_fake_host_open_files(fake));
	DD_EXPECT_STATUS(t, DD_NOT_FOUND,
	                 dos_host_copy_file(&table, dos_test_str("C:\\NOPE.DAT"), dos_test_str("C:\\C.DAT")));
	DD_EXPECT(t, !dos_fake_host_has_file(fake, "C:\\C.DAT"));

	copies_asked = 0;
	table.file_copy = counted_copy;
	DD_EXPECT_OK(t, dos_host_copy_file(&table, dos_test_str("C:\\A.DAT"), dos_test_str("C:\\D.DAT")));
	DD_EXPECT_EQ_U64(t, 1, copies_asked);
	DD_EXPECT(t, !dos_fake_host_has_file(fake, "C:\\D.DAT"));
	dos_fake_host_destroy(fake);
}

/* Opens A.TXT with AH=3Dh and prints Y when that failed, N when it did not:
   mov ax,3D00h / mov dx,0115h / int 21h / mov dl,'N' / jnc +2 / mov dl,'Y' / mov ah,2 / int 21h / int 20h / nop /
   "A.TXT" */
// clang-format off
static const uint8_t open_com[] = {
	0xb8, 0x00, 0x3d, 0xba, 0x15, 0x01, 0xcd, 0x21, 0xb2, 0x4e, 0x73, 0x02, 0xb2, 0x59, 0xb4, 0x02,
	0xcd, 0x21, 0xcd, 0x20, 0x90, 'A', '.', 'T', 'X', 'T', 0
};
// clang-format on

/* What the open program printed with host as the machine's host: none at all when host is null. */
static bool open_failed(dd_test* t, const dos_host* host)
{
	const dos_test_outcome out = dos_test_run(t, dd_view_of(open_com, sizeof open_com), DOS_CPU_I386, host);
	DD_EXPECT(t, out.loaded && out.exited);
	return dos_test_contains(out.screen, "Y") && !dos_test_contains(out.screen, "N");
}

/* With no host the drive has nothing on it; a table with no file_open takes the host away. */
static void test_no_host(dd_test* t)
{
	DD_EXPECT(t, open_failed(t, NULL));
	dos_fake_host* fake = dos_fake_host_create(t);
	if (fake == NULL)
	{
		return;
	}
	DD_EXPECT(t, dos_fake_host_add_text(fake, "C:\\A.TXT", "a"));
	const dos_host table = dos_fake_host_table(fake);
	DD_EXPECT(t, !open_failed(t, &table));

	dos_machine* m = dos_test_machine(t);
	if (m != NULL)
	{
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, dos_machine_set_current_directory(m, dos_test_str("C:\\")));
		dos_machine_set_host(m, &table);
		DD_EXPECT_OK(t, dos_machine_set_current_directory(m, dos_test_str("C:\\")));
		dos_host none;
		memset(&none, 0, sizeof none);
		dos_machine_set_host(m, &none);
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, dos_machine_set_current_directory(m, dos_test_str("C:\\")));
		dos_machine_start_shell(m);
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, dos_machine_run_program(m, dos_test_str("A"), dos_test_str("")));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(fake);
}

static void leave_resources_open(dd_test* t, dos_machine* m, dos_fake_host* fake)
{
	/* Open A.TXT, find the first *.* match, and stop at a loop without closing either. */
	// clang-format off
	static const uint8_t program[] = {
		0xb8, 0x00, 0x3d, 0xba, 0x14, 0x01, 0xcd, 0x21, 0xb4, 0x4e, 0x31, 0xc9, 0xba, 0x1a, 0x01, 0xcd,
		0x21, 0xeb, 0xfe, 0x90, 'A', '.', 'T', 'X', 'T', 0, '*', '.', '*', 0
	};
	// clang-format on
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(program, sizeof program), dos_test_str("C:\\OPEN.COM"),
	                                         dos_test_str(""), NULL));
	dos_test_frames(m, 1);
	DD_EXPECT_EQ_U64(t, 1, dos_fake_host_open_files(fake));
	DD_EXPECT_EQ_U64(t, 1, dos_fake_host_open_searches(fake));
}

static void expect_resources_closed(dd_test* t, dos_fake_host* fake)
{
	DD_EXPECT_EQ_U64(t, 0, dos_fake_host_open_files(fake));
	DD_EXPECT_EQ_U64(t, 0, dos_fake_host_open_searches(fake));
}

static void test_resource_lifecycle(dd_test* t)
{
	dos_fake_host* fake = dos_fake_host_create(t);
	dos_fake_host* replacement = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (fake != NULL && replacement != NULL && m != NULL)
	{
		DD_EXPECT(t, dos_fake_host_add_text(fake, "C:\\A.TXT", "old"));
		DD_EXPECT(t, dos_fake_host_add_text(replacement, "C:\\A.TXT", "new"));
		const dos_host old = dos_fake_host_table(fake);
		const dos_host next = dos_fake_host_table(replacement);
		dos_machine_set_host(m, &old);
		leave_resources_open(t, m, fake);
		dos_machine_reset(m);
		expect_resources_closed(t, fake);
		leave_resources_open(t, m, fake);
		DD_EXPECT_STATUS(t, DD_NOT_FOUND, dos_machine_power_on(m, 0, NULL));
		expect_resources_closed(t, fake);
		leave_resources_open(t, m, fake);
		dos_machine_set_host(m, &next);
		expect_resources_closed(t, fake);
		leave_resources_open(t, m, replacement);
		dos_machine_close(m);
		dos_machine_close(m);
		expect_resources_closed(t, replacement);
		dos_machine_set_host(m, &next);
		leave_resources_open(t, m, replacement);
	}
	dos_test_machine_free(t, m);
	if (replacement != NULL)
	{
		expect_resources_closed(t, replacement);
	}
	dos_fake_host_destroy(replacement);
	dos_fake_host_destroy(fake);
}

/* The trace lines a host was given, the first of them kept. */
static struct
{
	uint32_t lines;
	char first[160];
} traced;

static void record_trace(void* ctx, dd_string text)
{
	(void)ctx;
	if (traced.lines == 0)
	{
		const size_t n = text.len < sizeof traced.first - 1 ? text.len : sizeof traced.first - 1;
		if (n != 0)
		{
			memcpy(traced.first, text.p, n);
		}
		traced.first[n] = '\0';
	}
	++traced.lines;
}

/* mov ah,9 / mov dx,010Ch / int 21h / mov ax,4C00h / int 21h / "HELLO$" */
// clang-format off
static const uint8_t hello_com[] = {
	0xb4, 0x09, 0xba, 0x0c, 0x01, 0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21,
	'H', 'E', 'L', 'L', 'O', '$'
};
// clang-format on

/* A line for every interrupt the program calls, once the machine traces, through the host's trace entry. */
static void test_trace(dd_test* t)
{
	dos_fake_host* fake = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (fake != NULL && m != NULL)
	{
		dos_host table = dos_fake_host_table(fake);
		table.trace = record_trace;
		memset(&traced, 0, sizeof traced);
		DD_EXPECT(t, dos_test_run_on(m, dd_view_of(hello_com, sizeof hello_com), &table));
		DD_EXPECT_EQ_U64(t, 0, traced.lines); /* not until it is asked */
		dos_machine_set_trace(m, true);
		DD_EXPECT(t, dos_test_run_on(m, dd_view_of(hello_com, sizeof hello_com), &table));
		DD_EXPECT(t, traced.lines >= 2); /* AH=09h and AH=4Ch at the least */
		DD_EXPECT(t, dos_test_contains(dd_string_cstr(traced.first), "INT 21h AX=09"));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(fake);
}

/* A host that takes the console gets what DOS writes, and the screen does not; INT 10h's text goes to the host's
   video_text whoever has the console. */
static void test_console_and_video(dd_test* t)
{
	dos_fake_host* fake = dos_fake_host_create(t);
	dos_machine* m = dos_test_machine(t);
	if (fake != NULL && m != NULL)
	{
		const dos_host table = dos_fake_host_table(fake);
		dos_fake_host_take_console(fake, true);
		DD_EXPECT(t, dos_test_run_on(m, dd_view_of(hello_com, sizeof hello_com), &table));
		DD_EXPECT_STR(t, "HELLO", dos_fake_host_console(fake));
		DD_EXPECT(t, !dos_test_contains(dos_test_screen(t, m), "HELLO"));

		/* mov ax,0E5Ah / int 10h / int 20h */
		static const uint8_t teletype[] = {0xb8, 0x5a, 0x0e, 0xcd, 0x10, 0xcd, 0x20};
		DD_EXPECT(t, dos_test_run_on(m, dd_view_of(teletype, sizeof teletype), &table));
		DD_EXPECT_STR(t, "Z", dos_fake_host_video(fake));
		DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "Z"));
	}
	dos_test_machine_free(t, m);
	dos_fake_host_destroy(fake);
}

static const dd_test_case cases[] = {
	{"optional_entries", test_optional_entries},
	{"copy_fallback", test_copy_fallback},
	{"no_host", test_no_host},
	{"resource_lifecycle", test_resource_lifecycle},
	{"trace", test_trace},
	{"console_and_video", test_console_and_video},
};

const dd_test_suite dos_host_suite = {"host", cases, sizeof cases / sizeof cases[0]};
