/* libdos by Zac Walker
 *
 * The machine as an instance: made in a static block with _size and _init, and from the tally with _create and
 * _destroy; refused allocations; the scratch it keeps in its block and grows through its config's allocator, given
 * back before each call returns; its settings, which outlive a reset; and what it hands back - the text screen and
 * guest memory into the caller's memory, the picture, the video and mouse state, and why it stopped. */

#include "libdos/machine.h"

#include "machine-state.h"

#include "fake_host.h"
#include "suites.h"
#include "support.h"

#include <string.h>

/* Room for a machine with no scratch, aligned as an allocator's block is. */
static uint64_t block_storage[(size_t)4 * 1024 * 1024 / sizeof(uint64_t)];

/* mov ah,9 / mov dx,010Ch / int 21h / mov ax,4C00h / int 21h / "HELLO$" */
// clang-format off
static const uint8_t hello_com[] = {
	0xb4, 0x09, 0xba, 0x0c, 0x01, 0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21,
	'H', 'E', 'L', 'L', 'O', '$'
};
// clang-format on

static dos_machine_config config_of(size_t scratch_size, const dd_allocator* alloc)
{
	dos_machine_config config;
	memset(&config, 0, sizeof config);
	config.model = DOS_CPU_I386;
	config.version_major = 5;
	config.version_minor = 0;
	config.scratch_size = scratch_size;
	config.alloc = alloc;
	return config;
}

/* A machine made in a block the caller supplies takes nothing from any allocator, and runs a program. */
static void test_init_static(dd_test* t)
{
	const dos_machine_config config = config_of(0, NULL);
	const size_t size = dos_machine_size(&config);
	if (!DD_EXPECT(t, size > sizeof(dos_machine) && size <= sizeof block_storage))
	{
		return;
	}
	const uint64_t asked = t->tally.asked;
	dos_machine* m = NULL;
	const dd_slice_u8 block = dd_slice_u8_make((uint8_t*)block_storage, size);
	DD_EXPECT_OK(t, dos_machine_init(block, &config, &m));
	if (m == NULL)
	{
		return;
	}
	DD_EXPECT(t, (const uint8_t*)m >= block.p && (const uint8_t*)m + sizeof(dos_machine) <= block.p + block.len);
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(hello_com, sizeof hello_com), dos_test_str("C:\\HELLO.COM"),
	                                         dos_test_str(""), NULL));
	dos_test_frames_until_exit(m, 10);
	DD_EXPECT(t, dos_machine_exited(m) && !dos_machine_faulted(m));
	DD_EXPECT(t, dos_test_contains(dos_test_screen(t, m), "HELLO"));
	DD_EXPECT_EQ_U64(t, asked, t->tally.asked);

	/* The size promised is enough wherever the block starts. */
	m = NULL;
	DD_EXPECT_OK(t, dos_machine_init(dd_slice_u8_make((uint8_t*)block_storage + 1, size), &config, &m));
	DD_EXPECT(t, m != NULL && ((uintptr_t)m & (_Alignof(dos_machine) - 1)) == 0);
}

/* A block too small, or none, is refused with the machine left unmade. */
static void test_init_too_small(dd_test* t)
{
	const dos_machine_config config = config_of(4096, NULL);
	const size_t size = dos_machine_size(&config);
	if (!DD_EXPECT(t, size <= sizeof block_storage))
	{
		return;
	}
	dos_machine* m = NULL;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 dos_machine_init(dd_slice_u8_make((uint8_t*)block_storage, sizeof(dos_machine)), &config, &m));
	DD_EXPECT(t, m == NULL);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, dos_machine_init(dd_slice_u8_make(NULL, 0), &config, &m));
	DD_EXPECT(t, m == NULL);
	/* The scratch counts: the size without it is too small. */
	const dos_machine_config bare = config_of(0, NULL);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL,
	                 dos_machine_init(dd_slice_u8_make((uint8_t*)block_storage + 1, dos_machine_size(&bare) - 1),
	                                  &config, &m));
	DD_EXPECT(t, m == NULL);
	DD_EXPECT(t, dos_machine_size(&config) == dos_machine_size(&bare) + 4096);
}

/* A machine made from an allocator is one block, of the size dos_machine_size says, given back whole. */
static void test_create_destroy(dd_test* t)
{
	const dos_machine_config config = config_of(DOS_TEST_SCRATCH, t->alloc);
	const uint64_t live = t->tally.live_count;
	const uint64_t bytes = t->tally.live_bytes;
	dos_machine* m = NULL;
	DD_EXPECT_OK(t, dos_machine_create(&config, t->alloc, &m));
	DD_EXPECT_EQ_U64(t, live + 1, t->tally.live_count);
	DD_EXPECT_EQ_U64(t, bytes + dos_machine_size(&config), t->tally.live_bytes);
	dos_machine_destroy(m, t->alloc);
	DD_EXPECT_EQ_U64(t, live, t->tally.live_count);
	dos_machine_destroy(NULL, t->alloc);
}

static dd_status create_and_destroy(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	(void)t;
	(void)ctx;
	const dos_machine_config config = config_of(0, alloc);
	dos_machine* m = NULL;
	const dd_status status = dos_machine_create(&config, alloc, &m);
	if (status == DD_OK)
	{
		dos_machine_destroy(m, alloc);
	}
	return status;
}

static void test_create_refused(dd_test* t)
{
	dd_test_refuse_each(t, create_and_destroy, NULL);
	dos_machine* m = NULL;
	const dos_machine_config config = config_of(0, t->alloc);
	dd_tally_refuse_nth(&t->tally, 1);
	DD_EXPECT_STATUS(t, DD_NO_MEMORY, dos_machine_create(&config, t->alloc, &m));
	t->tally.refuse_at = 0;
	DD_EXPECT(t, m == NULL);
}

/* A parent that EXECs C:\KID.COM, whose image the machine reads into its scratch, and what it showed. */
typedef struct exec_run
{
	dd_view_u8 parent;
	const dos_host* host;
	uint32_t odd; /* runs that ended neither with the child run nor with DOS out of memory */
} exec_run;

static dd_string run_parent(dd_test* t, dos_machine* m, const exec_run* run)
{
	dos_machine_set_cpu_model(m, DOS_CPU_I8086_STRICT);
	dos_machine_set_host(m, run->host);
	if (dos_machine_load_program(m, run->parent, dos_test_str("C:\\TEST.COM"), dos_test_str(""), NULL) != DD_OK)
	{
		return dd_string_make(NULL, 0);
	}
	dos_test_frames_until_exit(m, 400);
	return dos_test_screen(t, m);
}

/* The machine works within its scratch, and past it through the allocator its config names: with neither, EXEC fails
   as DOS does for want of memory, and the parent carries on. */
static void test_scratch(dd_test* t)
{
	const dd_view_u8 parent = dos_test_program_for(t, "parent", DOS_TEST_8086);
	const dd_view_u8 child = dos_test_program_for(t, "child", DOS_TEST_8086);
	dos_fake_host* host = dos_fake_host_create(t);
	if (parent.len == 0 || child.len == 0 || host == NULL)
	{
		dos_fake_host_destroy(host);
		return;
	}
	DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\KID.COM", child));
	const dos_host table = dos_fake_host_table(host);
	exec_run run = {parent, &table, 0};

	static const struct
	{
		size_t scratch;
		bool grows;
		const char* shown;
	} runs[] = {
		{65536, false, "PXQ"}, /* within the block */
		{0, true, "PXQ"},      /* through the allocator */
		{0, false, "P!"},      /* neither: DOS's out of memory */
	};
	for (size_t i = 0; i < sizeof runs / sizeof runs[0]; ++i)
	{
		const dos_machine_config config = config_of(runs[i].scratch, runs[i].grows ? t->alloc : NULL);
		dos_machine* m = NULL;
		if (!DD_EXPECT_OK(t, dos_machine_create(&config, t->alloc, &m)))
		{
			continue;
		}
		const uint64_t live = t->tally.live_count;
		const dd_string screen = run_parent(t, m, &run);
		DD_EXPECT(t, dos_test_contains(screen, runs[i].shown));
		DD_EXPECT_EQ_U64(t, live, t->tally.live_count); /* every piece of scratch went back */
		dos_machine_destroy(m, t->alloc);
	}
	dos_fake_host_destroy(host);
}

static dd_status refusable_exec(dd_test* t, const dd_allocator* alloc, void* ctx)
{
	exec_run* run = (exec_run*)ctx;
	const dos_machine_config config = config_of(0, alloc);
	dos_machine* m = NULL;
	dd_status status = dos_machine_create(&config, alloc, &m);
	if (status != DD_OK)
	{
		return status;
	}
	const dd_string screen = run_parent(t, m, run);
	if (dos_test_contains(screen, "PXQ"))
	{
		status = DD_OK;
	}
	else if (dos_test_contains(screen, "P!"))
	{
		status = DD_NO_MEMORY;
	}
	else
	{
		status = DD_MALFORMED;
		++run->odd;
	}
	dos_machine_destroy(m, alloc);
	return status;
}

/* Every allocation the machine makes - its block, and each piece of scratch EXEC takes - refused in turn: a refused
   piece is DOS's out of memory, and nothing is left behind. */
static void test_scratch_refused(dd_test* t)
{
	const dd_view_u8 parent = dos_test_program_for(t, "parent", DOS_TEST_8086);
	const dd_view_u8 child = dos_test_program_for(t, "child", DOS_TEST_8086);
	dos_fake_host* host = dos_fake_host_create(t);
	if (parent.len != 0 && child.len != 0 && host != NULL && dos_fake_host_add_file(host, "C:\\KID.COM", child))
	{
		const dos_host table = dos_fake_host_table(host);
		exec_run run = {parent, &table, 0};
		dd_test_refuse_each(t, refusable_exec, &run);
		DD_EXPECT_EQ_U64(t, 0, run.odd);
	}
	dos_fake_host_destroy(host);
}

/* The settings outlive a reset. */
static void test_settings(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	DD_EXPECT_EQ_U64(t, 8000000, dos_machine_cpu_hz(m));
	DD_EXPECT_EQ_U64(t, 8000000 / 60, dos_machine_cycles_per_frame(m));
	dos_machine_set_cpu_hz(m, 4770000);
	DD_EXPECT_EQ_U64(t, 4770000 / 60, dos_machine_cycles_per_frame(m));
	dos_machine_set_render_enabled(m, false);
	dos_machine_set_audio_enabled(m, true);
	dos_machine_reset(m);
	DD_EXPECT_EQ_U64(t, 4770000, dos_machine_cpu_hz(m));
	DD_EXPECT(t, !m->vga.render_enabled && m->sound.enabled);
	DD_EXPECT_EQ_U64(t, 0, dos_machine_cycles(m));

	/* An empty variable, or more than the environment holds, is refused, with the environment as it was. */
	const dd_string empty[] = {dos_test_str("A=1"), dd_string_make(NULL, 0)};
	const dd_view_string with_empty = {empty, 2};
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dos_machine_set_environment(m, with_empty));
	static char long_text[5000];
	memset(long_text, 'A', sizeof long_text);
	long_text[0] = 'X';
	long_text[1] = '=';
	const dd_string large[] = {dd_string_make((const uint8_t*)long_text, sizeof long_text)};
	const dd_view_string too_large = {large, 1};
	DD_EXPECT_STATUS(t, DD_TOO_LARGE, dos_machine_set_environment(m, too_large));
	const dd_view_string none = {NULL, 0};
	DD_EXPECT_OK(t, dos_machine_set_environment(m, none));

	/* What INT 21h AH=30h reports: mov ah,30h / int 21h / mov [0200h],ax / mov ax,4C00h / int 21h. */
	dos_machine_set_dos_version(m, 6, 22);
	static const uint8_t version[] = {0xb4, 0x30, 0xcd, 0x21, 0xa3, 0x00, 0x02, 0xb8, 0x00, 0x4c, 0xcd, 0x21};
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(version, sizeof version), dos_test_str("C:\\VER.COM"),
	                                         dos_test_str(""), NULL));
	const uint32_t psp = (uint32_t)m->dos.psp_segment << 4;
	dos_test_frames_until_exit(m, 10);
	uint8_t reported[2] = {0, 0};
	DD_EXPECT_OK(t, dos_machine_read_memory(m, psp + 0x200, dd_slice_u8_make(reported, sizeof reported)));
	DD_EXPECT(t, reported[0] == 6 && reported[1] == 22);
	dos_test_machine_free(t, m);
}

/* The text screen goes into the caller's memory, or says how much it needs and writes nothing. */
static void test_text_screen(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	DD_EXPECT_OK(t, dos_machine_load_program(m, dd_view_of(hello_com, sizeof hello_com), dos_test_str("C:\\HELLO.COM"),
	                                         dos_test_str(""), NULL));
	dos_test_frames_until_exit(m, 10);
	uint8_t small[8];
	memset(small, 0x55, sizeof small);
	size_t needed = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, dos_machine_text_screen(m, dd_slice_u8_make(small, sizeof small), &needed));
	DD_EXPECT(t, needed > sizeof small && small[0] == 0x55 && small[sizeof small - 1] == 0x55);
	static uint8_t text[DOS_TEST_SCREEN_SIZE];
	size_t length = 0;
	if (DD_EXPECT(t, needed < sizeof text))
	{
		/* Exactly the bytes it needs, and nothing past them: the blank rows at the bottom are not written out. */
		memset(text, 0x55, sizeof text);
		DD_EXPECT_OK(t, dos_machine_text_screen(m, dd_slice_u8_make(text, needed), &length));
		DD_EXPECT_EQ_U64(t, needed, length + 1);
		DD_EXPECT_EQ_U64(t, 0, text[length]);
		DD_EXPECT_EQ_U64(t, 0x55, text[needed]);
		DD_EXPECT(t, length > 0 && text[length - 1] == '\n');
		DD_EXPECT_EQ_U64(t, 25, dos_test_count(dd_string_make(text, length), "\n")); /* one line a row */
		DD_EXPECT(t, dos_test_contains(dd_string_make(text, length), "HELLO"));
	}
	dos_test_machine_free(t, m);
}

/* Guest memory is copied to and from the caller's memory, within the address space. */
static void test_memory(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	static const uint8_t bytes[] = {1, 2, 3, 4};
	uint8_t back[4] = {0, 0, 0, 0};
	DD_EXPECT_OK(t, dos_machine_write_memory(m, 0x50000, dd_view_of(bytes, sizeof bytes)));
	DD_EXPECT_OK(t, dos_machine_read_memory(m, 0x50000, dd_slice_u8_make(back, sizeof back)));
	DD_EXPECT_BYTES(t, dd_view_of(bytes, sizeof bytes), dd_view_of(back, sizeof back));
	DD_EXPECT_EQ_U64(t, 3, dos_mem_read8(m, 0x50002));
	/* The top of the address space, and past it. */
	DD_EXPECT_OK(t, dos_machine_read_memory(m, DOS_ADDRESS_SPACE - 4, dd_slice_u8_make(back, sizeof back)));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT,
	                 dos_machine_read_memory(m, DOS_ADDRESS_SPACE - 3, dd_slice_u8_make(back, sizeof back)));
	DD_EXPECT_STATUS(t, DD_INVALID_ARGUMENT, dos_machine_write_memory(m, UINT32_MAX, dd_view_of(bytes, sizeof bytes)));
	/* In the display adapter's window, what lies under it rather than display memory. */
	dos_vga_set_mode(m, 0x13);
	dos_mem_write8(m, 0xa0000, 42);
	DD_EXPECT_OK(t, dos_machine_read_memory(m, 0xa0000, dd_slice_u8_make(back, 1)));
	DD_EXPECT_EQ_U64(t, m->memory[0xa0000], back[0]);
	dos_test_machine_free(t, m);
}

/* The picture as words and as dd.h's pixels, the video state, and the mouse. */
static void test_picture_and_mouse(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	dos_machine_start_shell(m);
	(void)dos_machine_exec(m, 1000);
	dos_video_info video;
	dos_machine_video(m, &video);
	DD_EXPECT(t, video.mode == 3 && video.text && video.columns == 80 && video.rows == 25);
	DD_EXPECT(t, video.width == dos_machine_width(m) && video.height == dos_machine_height(m));
	const dd_view_u32 words = dos_machine_framebuffer(m);
	DD_EXPECT_EQ_U64(t, (uint64_t)dos_machine_width(m) * (uint64_t)dos_machine_height(m), words.len);
	const dd_image_view picture = dos_machine_picture(m);
	DD_EXPECT(t, picture.format == DD_PIXEL_BGRX8 && picture.width == dos_machine_width(m) &&
	                 picture.height == dos_machine_height(m) && picture.stride == (ptrdiff_t)picture.width * 4);
	DD_EXPECT(t, (const void*)picture.pixels == (const void*)words.p);

	/* The mouse at the middle of the picture is at the middle of the driver's 640 x 200, whatever the picture's size:
	   mode 13h's 320 x 200 is half as wide. */
	dos_vga_set_mode(m, 0x13);
	DD_EXPECT(t, dos_machine_width(m) == 320 && dos_machine_height(m) == 200);
	dos_machine_mouse_move(m, 160, 100);
	dos_machine_mouse_button(m, 0, true);
	dos_machine_mouse_button(m, 2, true);
	dos_machine_mouse_button(m, 7, true);
	dos_mouse_info mouse;
	dos_machine_mouse(m, &mouse);
	DD_EXPECT(t, mouse.x == 320 && mouse.y == 100 && mouse.buttons == 5 && !mouse.visible);
	dos_machine_mouse_button(m, 0, false);
	dos_machine_mouse(m, &mouse);
	DD_EXPECT_EQ_U64(t, 4, mouse.buttons);
	dos_test_machine_free(t, m);
}

/* Why a machine stopped: nothing on a new machine, the emulator's reason when it stops a program, and nothing again
   after a reset. */
static void test_errors(dd_test* t)
{
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return;
	}
	DD_EXPECT_STATUS(t, DD_OK, dos_machine_error(m)->status);
	DD_EXPECT(t, dos_machine_error(m)->text[0] == 0 && !dos_machine_faulted(m));
	dos_machine_set_cpu_model(m, DOS_CPU_I8086_STRICT);
	static const uint8_t pusha[] = {0x60};
	dos_test_load_code(m, dd_view_of(pusha, sizeof pusha));
	dos_test_step(m, 1);
	DD_EXPECT(t, dos_machine_faulted(m) && dos_machine_exited(m));
	DD_EXPECT_EQ_U64(t, 255, dos_machine_exit_code(m));
	DD_EXPECT_STATUS(t, DD_UNSUPPORTED, dos_machine_error(m)->status);
	DD_EXPECT(t, dos_test_contains(dd_string_cstr(dos_machine_error(m)->text), "not available on an 8086"));
	dos_machine_reset(m);
	DD_EXPECT(t, !dos_machine_faulted(m) && !dos_machine_exited(m) && dos_machine_error(m)->text[0] == 0);
	dos_test_machine_free(t, m);
}

static const dd_test_case cases[] = {
	{"init_static", test_init_static},
	{"init_too_small", test_init_too_small},
	{"create_destroy", test_create_destroy},
	{"create_refused", test_create_refused},
	{"scratch", test_scratch},
	{"scratch_refused", test_scratch_refused},
	{"settings", test_settings},
	{"text_screen", test_text_screen},
	{"memory", test_memory},
	{"picture_and_mouse", test_picture_and_mouse},
	{"errors", test_errors},
};

const dd_test_suite dos_instance_suite = {"instance", cases, sizeof cases / sizeof cases[0]};
