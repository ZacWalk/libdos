/* libdos by Zac Walker
 *
 * See support.h. */

#include "support.h"

#include "machine-state.h"

#include <stdio.h>
#include <string.h>

/* The text screen, which one test reads at a time. */
static uint8_t screen_storage[DOS_TEST_SCREEN_SIZE];

dd_string dos_test_str(const char* text)
{
	return dd_string_cstr(text);
}

dos_machine* dos_test_machine(dd_test* t)
{
	dos_machine_config config;
	memset(&config, 0, sizeof config);
	config.model = DOS_CPU_I386;
	config.version_major = 5;
	config.version_minor = 0;
	config.scratch_size = DOS_TEST_SCRATCH;
	config.alloc = t->alloc;
	dos_machine* m = NULL;
	if (!DD_EXPECT_OK(t, dos_machine_create(&config, t->alloc, &m)))
	{
		return NULL;
	}
	return m;
}

void dos_test_machine_free(dd_test* t, dos_machine* m)
{
	dos_machine_destroy(m, t->alloc);
}

dd_string dos_test_screen(dd_test* t, const dos_machine* m)
{
	size_t length = 0;
	if (!DD_EXPECT_OK(t, dos_machine_text_screen(m, dd_slice_u8_make(screen_storage, sizeof screen_storage), &length)))
	{
		return dd_string_make(NULL, 0);
	}
	return dd_string_make(screen_storage, length);
}

size_t dos_test_count(dd_string text, const char* needle)
{
	const size_t n = strlen(needle);
	size_t count = 0;
	size_t i = 0;
	if (n == 0 || text.p == NULL)
	{
		return 0;
	}
	while (i + n <= text.len)
	{
		if (memcmp(text.p + i, needle, n) == 0)
		{
			++count;
			i += n;
		}
		else
		{
			++i;
		}
	}
	return count;
}

bool dos_test_contains(dd_string text, const char* needle)
{
	return dos_test_count(text, needle) != 0;
}

bool dos_test_same(dd_string text, dd_view_u8 bytes)
{
	return dd_view_u8_eq(dd_string_bytes(text), bytes);
}

void dos_test_frames(dos_machine* m, uint32_t frames)
{
	for (uint32_t i = 0; i < frames; ++i)
	{
		(void)dos_machine_exec(m, dos_machine_cycles_per_frame(m));
	}
}

void dos_test_frames_until_exit(dos_machine* m, uint32_t frames)
{
	for (uint32_t i = 0; i < frames && !dos_machine_exited(m); ++i)
	{
		(void)dos_machine_exec(m, dos_machine_cycles_per_frame(m));
	}
}

void dos_test_type(dos_machine* m, const char* text)
{
	for (const char* p = text; *p != '\0'; ++p)
	{
		dos_machine_push_key(m, 0, (uint8_t)*p);
	}
}

void dos_test_press(dos_machine* m, dos_machine_key key, uint32_t frames)
{
	dos_machine_key_down(m, key);
	dos_machine_key_up(m, key);
	dos_test_frames(m, frames);
}

void dos_test_load_code(dos_machine* m, dd_view_u8 code)
{
	const size_t room = sizeof m->memory - 0x20000;
	const size_t length = code.len < room ? code.len : room;
	if (length != 0)
	{
		memcpy(m->memory + 0x20000, code.p, length);
	}
	dos_cpu_set_cs(&m->cpu, 0x2000);
	m->cpu.ip = 0;
	dos_cpu_set_ds(&m->cpu, 0x2000);
	dos_cpu_set_es(&m->cpu, 0x2000);
	dos_cpu_set_ss(&m->cpu, 0x3000);
	dos_cpu_set_sp(&m->cpu, 0xfffe);
	m->cpu.flags = 0x0202;
	m->cpu.halted = false;
	m->cpu.interrupt_shadow = false;
}

void dos_test_step(dos_machine* m, uint32_t count)
{
	for (uint32_t i = 0; i < count; ++i)
	{
		(void)dos_cpu_step(m);
	}
}

dd_view_u8 dos_test_program(dd_test* t, const char* name)
{
	return dd_test_fixture(t, name);
}

const char* dos_test_cpu_name(dos_test_cpu cpu)
{
	switch (cpu)
	{
	case DOS_TEST_8086: return "8086";
	case DOS_TEST_386: return "386";
	}
	return "8086";
}

dd_view_u8 dos_test_program_for(dd_test* t, const char* name, dos_test_cpu cpu)
{
	char file[128];
	(void)snprintf(file, sizeof file, "%s-%s.com", name, dos_test_cpu_name(cpu));
	return dos_test_program(t, file);
}

dos_cpu_model dos_test_model(dos_test_cpu cpu)
{
	switch (cpu)
	{
	case DOS_TEST_8086: return DOS_CPU_I8086_STRICT;
	case DOS_TEST_386: return DOS_CPU_I386;
	}
	return DOS_CPU_I386;
}

dos_test_outcome dos_test_run(dd_test* t, dd_view_u8 image, dos_cpu_model model, const dos_host* host)
{
	dos_test_outcome out;
	memset(&out, 0, sizeof out);
	out.screen = dd_string_make(NULL, 0);
	if (image.len == 0)
	{
		return out;
	}
	dos_machine* m = dos_test_machine(t);
	if (m == NULL)
	{
		return out;
	}
	dos_machine_set_cpu_model(m, model);
	if (host != NULL)
	{
		dos_machine_set_host(m, host);
	}
	if (dos_machine_load_program(m, image, dos_test_str("C:\\TEST.COM"), dos_test_str(""), NULL) == DD_OK)
	{
		out.loaded = true;
		dos_test_frames_until_exit(m, 400);
		out.exited = dos_machine_exited(m);
		out.exit_code = dos_machine_exit_code(m);
		out.screen = dos_test_screen(t, m);
	}
	dos_test_machine_free(t, m);
	return out;
}

bool dos_test_run_on(dos_machine* m, dd_view_u8 image, const dos_host* host)
{
	dos_machine_set_host(m, host);
	if (dos_machine_load_program(m, image, dos_test_str("C:\\TEST.COM"), dos_test_str(""), NULL) != DD_OK)
	{
		return false;
	}
	dos_test_frames_until_exit(m, 2000);
	return true;
}
