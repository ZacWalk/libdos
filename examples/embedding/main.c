/* A native C17 host running a self-contained DOS .COM, without a folder or a UI. */

#include "libdos/machine.h"

#include <stdio.h>
#include <stdlib.h>

static void* example_alloc(void* ctx, size_t size)
{
	(void)ctx;
	return malloc(size);
}

static void example_free(void* ctx, void* p, size_t size)
{
	(void)ctx;
	(void)size;
	free(p);
}

static int run(dos_machine* machine)
{
	// Print the string at PSP:010Ch with INT 21h/AH=09h, then exit with code 0.
	// clang-format off
	static const uint8_t program[] = {
		0xb4, 0x09, 0xba, 0x0c, 0x01, 0xcd, 0x21, 0xb8, 0x00, 0x4c, 0xcd, 0x21,
		'H', 'e', 'l', 'l', 'o', ' ', 'f', 'r', 'o', 'm', ' ', 'l', 'i', 'b', 'd', 'o', 's', '$'
	};
	// clang-format on
	dd_error error = {0};
	if (dos_machine_load_program(machine, dd_view_of(program, sizeof program), dd_string_cstr("C:\\HELLO.COM"),
	                             dd_string_cstr(""), &error) != DD_OK)
	{
		fprintf(stderr, "%s\n", error.text);
		return EXIT_FAILURE;
	}
	for (unsigned frame = 0; frame < 60 && !dos_machine_exited(machine) && !dos_machine_faulted(machine); ++frame)
	{
		(void)dos_machine_exec(machine, dos_machine_cycles_per_frame(machine));
	}
	if (dos_machine_faulted(machine))
	{
		fprintf(stderr, "%s\n", dos_machine_error(machine)->text);
		return EXIT_FAILURE;
	}
	if (!dos_machine_exited(machine) || dos_machine_exit_code(machine) != 0)
	{
		fprintf(stderr, "The DOS program did not exit successfully within its frame budget.\n");
		return EXIT_FAILURE;
	}

	uint8_t screen[4096];
	size_t length = 0;
	if (dos_machine_text_screen(machine, dd_slice_of(screen, sizeof screen), &length) != DD_OK ||
	    fwrite(screen, 1, length, stdout) != length || fflush(stdout) != 0)
	{
		fprintf(stderr, "Could not print the emulated text screen.\n");
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}

int main(void)
{
	const dd_allocator alloc = {example_alloc, example_free, NULL};
	const dos_machine_config config = {.model = DOS_CPU_I386, .version_major = 5};
	dos_machine* machine = NULL;
	if (dos_machine_create(&config, &alloc, &machine) != DD_OK)
	{
		fprintf(stderr, "Could not create the DOS machine.\n");
		return EXIT_FAILURE;
	}
	const int result = run(machine);
	dos_machine_destroy(machine, &alloc);
	return result;
}
