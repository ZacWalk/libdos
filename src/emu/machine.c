// libdos by Zac Walker
//
// The machine: its block, memory, the I/O port map, the interrupt stubs that make the emulator's DOS and BIOS
// reachable through the vector table, the exec loop a host drives, and what a host reads back.

#include "libdos/machine.h"

#include "host-calls.h"
#include "machine-state.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

// Every vector the emulator services points at a stub in the callback page. A program can therefore chain to "the
// previous handler" and still reach us, and can equally take a vector over completely.
static const uint32_t stub_stride = 8;
static const uint8_t callback_eoi = 0xff;

// A machine starts at its block's first byte when the block comes from an allocator, which aligns to 8.
_Static_assert(_Alignof(dos_machine) <= 8, "a machine is aligned as an allocator's block is");

// Host key to XT scancode. Index is dos_machine_key.
// clang-format off
static const uint8_t scancode_table[] = {
	0x00, 0x01, 0x3b, 0x3c, 0x3d, 0x3e, 0x3f, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58,
	0x29, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e,
	0x0f, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x2b,
	0x3a, 0x1e, 0x1f, 0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x1c,
	0x2a, 0x2c, 0x2d, 0x2e, 0x2f, 0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36,
	0x1d, 0x38, 0x39, 0x38, 0x1d,
	0x52, 0x53, 0x47, 0x4f, 0x49, 0x51, 0x48, 0x50, 0x4b, 0x4d,
	0x45, 0x35, 0x37, 0x4a, 0x4e, 0x1c, 0x53,
	0x52, 0x4f, 0x50, 0x51, 0x4b, 0x4c, 0x4d, 0x47, 0x48, 0x49,
	0x37, 0x46, 0x00,
};
// clang-format on

_Static_assert(sizeof scancode_table == DOS_MACHINE_KEY_COUNT, "a scancode for every key");

static uint8_t key_scancode(dos_machine_key key)
{
	const size_t index = (size_t)key;
	return index < sizeof scancode_table ? scancode_table[index] : 0;
}

static void draw_mouse_pointer(dos_machine* s)
{
	const dos_mouse_state* m = &s->bios.mouse;
	dos_vga_state* v = &s->vga;
	if (!m->present || m->visible < 0 || v->width == 0 || v->height == 0)
	{
		return;
	}

	// A plain arrow, one bit per pixel, drawn over the finished frame.
	static const uint16_t arrow[16] = {
		0x0000, 0x4000, 0x6000, 0x7000, 0x7800, 0x7c00, 0x7e00, 0x7f00,
		0x7f80, 0x7c00, 0x6c00, 0x4600, 0x0600, 0x0300, 0x0300, 0x0000,
	};

	// The picture's size, at most DOS_VGA_MAX_WIDTH x MAX_HEIGHT, signed as the mouse's units are.
	const int32_t width = (int32_t)v->width;
	const int32_t height = (int32_t)v->height;
	const int32_t span_x = m->max_x - m->min_x + 1;
	const int32_t span_y = m->max_y - m->min_y + 1;
	const int32_t x0 = span_x > 0 ? (m->x - m->min_x) * width / span_x : 0;
	const int32_t y0 = span_y > 0 ? (m->y - m->min_y) * height / span_y : 0;

	for (int32_t y = 0; y < 16; ++y)
	{
		for (int32_t x = 0; x < 9; ++x)
		{
			const int32_t px = x0 + x;
			const int32_t py = y0 + y;
			if ((arrow[y] & (0x8000u >> x)) == 0 || px < 0 || py < 0 || px >= width || py >= height)
			{
				continue;
			}
			uint32_t* pixel = &v->framebuffer[(size_t)py * v->width + (size_t)px];
			*pixel = *pixel > 0x808080 ? 0x000000 : 0xffffff;
		}
	}
}

uint32_t dos_machine_stub_address(uint8_t vector)
{
	return ((uint32_t)DOS_CALLBACK_SEGMENT << 4) + DOS_CALLBACK_OFFSET + (uint32_t)vector * stub_stride;
}

void dos_machine_install_vector(dos_machine* s, uint8_t vector)
{
	const uint16_t offset = (uint16_t)(DOS_CALLBACK_OFFSET + (uint32_t)vector * stub_stride);
	uint8_t* stub = s->memory + dos_machine_stub_address(vector);

	size_t at = 0;
	stub[at++] = DOS_CALLBACK_OPCODE;
	stub[at++] = vector;
	if (vector == 0x08)
	{
		// The BIOS timer handler chains to INT 1Ch before acknowledging.
		stub[at++] = 0xcd;
		stub[at++] = 0x1c;
		stub[at++] = DOS_CALLBACK_OPCODE;
		stub[at++] = callback_eoi;
	}
	stub[at] = 0xcf; // IRET

	dos_mem_write16(s, (uint32_t)vector * 4, offset);
	dos_mem_write16(s, (uint32_t)vector * 4 + 2, DOS_CALLBACK_SEGMENT);
}

void dos_machine_callback(dos_machine* s, uint8_t index)
{
	if (index == callback_eoi)
	{
		dos_pic_write(s, 0x20, 0x20);
		return;
	}
	if (index == DOS_CALLBACK_POWER_ON)
	{
		// Only the boot ROM's reset entry holds this callback; a program under the mapped DOS that runs into it does not
		// wipe that DOS.
		if (!s->boot_mode)
		{
			return;
		}
		// The cycle count runs on through a reboot: the host's exec loop is still measuring against it.
		const uint64_t cycles = s->cycles;
		dos_machine_reset(s);
		s->cycles = cycles;
		(void)dos_bios_bootstrap(s); // a disk that has gone stops the machine, which says why
		return;
	}

	// An interrupt-level trace is how you find out why a program gave up, so it reports the call before it is serviced.
	if (s->trace && dos_host_present(&s->host) && index != 0x08 && index != 0x09)
	{
		const dos_cpu_state* c = &s->cpu;
		char text[160] = {0};
		const uint16_t from_segment = dos_mem_read16(s,
		                                             dos_linear_address(dos_cpu_ss(c), (uint16_t)(dos_cpu_sp(c) + 2)));
		const uint16_t from_offset = dos_mem_read16(s, dos_linear_address(dos_cpu_ss(c), dos_cpu_sp(c)));
		(void)snprintf(text, sizeof text,
		               "INT %02" PRIX8 "h AX=%04" PRIX16 " BX=%04" PRIX16 " CX=%04" PRIX16 " DX=%04" PRIX16
		               " DS=%04" PRIX16 " ES=%04" PRIX16 " from %04" PRIX16 ":%04" PRIX16,
		               index, dos_cpu_ax(c), dos_cpu_bx(c), dos_cpu_cx(c), dos_cpu_dx(c), dos_cpu_ds(c), dos_cpu_es(c),
		               from_segment, from_offset);
		dos_host_trace(&s->host, dd_string_cstr(text));
	}

	if (!s->boot_mode && dos_interrupt(s, index))
	{
		return;
	}
	(void)dos_bios_interrupt(s, index); // anything else falls through to the IRET in the stub
}

dd_string dos_read_string(dos_machine* s, uint16_t segment, uint16_t offset, dd_slice_u8 out, uint8_t terminator)
{
	if (out.len == 0)
	{
		return dos_string_make(NULL, 0);
	}
	size_t length = 0;
	while (length < out.len - 1)
	{
		const uint8_t c = dos_read8(s, segment, (uint16_t)(offset + length));
		if (c == terminator)
		{
			break;
		}
		out.p[length++] = c;
	}
	out.p[length] = 0;
	return dos_string_make(out.p, length);
}

uint8_t dos_io_read8(dos_machine* s, uint16_t port)
{
	switch (port)
	{
	case 0x20:
	case 0x21:
	case 0xa0:
	case 0xa1: return dos_pic_read(s, port);
	case 0x40:
	case 0x41:
	case 0x42:
	case 0x43: return dos_pit_read(s, port);
	case 0x60:
	case 0x64: return dos_kbd_read(s, port);
	case 0x61:
		// Bit 4 is the refresh signal; timing loops watch it move.
		return (uint8_t)((s->kbd.port_61 & 0x0f) | ((s->cycles & 0x40) != 0 ? 0x10 : 0x00));
	case 0x201: return 0xf0; // no joystick attached
	case 0x388:
	case 0x389: return dos_opl_read_status(s);
	case 0x92: return 0x02; // system control port A: the A20 gate reads as open, though addresses wrap at 1 MiB
	default: return port >= 0x3b0 && port <= 0x3df ? dos_vga_port_read(s, port) : 0xff;
	}
}

void dos_io_write8(dos_machine* s, uint16_t port, uint8_t value)
{
	switch (port)
	{
	case 0x20:
	case 0x21:
	case 0xa0:
	case 0xa1: dos_pic_write(s, port, value); return;
	case 0x40:
	case 0x41:
	case 0x42:
	case 0x43: dos_pit_write(s, port, value); return;
	case 0x60:
	case 0x64: dos_kbd_write(s, port, value); return;
	case 0x61:
		dos_pit_sync(s); // the gate decides whether channel 2 has been counting
		s->kbd.port_61 = value;
		s->pit.channel[2].gate = (value & 1) != 0;
		dos_sound_queue_write(s, 0x61, value);
		return;
	case 0x388:
	case 0x389: dos_sound_queue_write(s, port, value); return;
	default:
		if (port >= 0x3b0 && port <= 0x3df)
		{
			dos_vga_port_write(s, port, value);
		}
		return;
	}
}

/* ---- The instance --------------------------------------------------------------------------------------------- */

// Where the scratch region starts in a machine's block, past the machine.
static bool machine_body(size_t* body)
{
	return dd_align_size(sizeof(dos_machine), 16, body);
}

size_t dos_machine_size(const dos_machine_config* config)
{
	size_t body = 0;
	size_t size = 0;
	DOS_CHECK(config != NULL);
	if (!machine_body(&body) || !dd_add_size(body, config->scratch_size, &size) ||
	    !dd_add_size(size, _Alignof(dos_machine) - 1, &size))
	{
		return SIZE_MAX;
	}
	return size;
}

// The machine's own work: the region of its block, and the allocator it grows through when there is one.
static void scratch_init(dd_arena* a, dd_slice_u8 region, const dd_allocator* alloc)
{
	if (alloc == NULL)
	{
		dd_arena_init(a, region);
		return;
	}
	dd_arena_init_growable(a, alloc, 0);
	a->base = region.p;
	a->cap = region.len;
}

dd_status dos_machine_init(dd_slice_u8 block, const dos_machine_config* config, dos_machine** out)
{
	const size_t align = _Alignof(dos_machine);
	size_t body = 0;
	size_t need = 0;
	DOS_CHECK(config != NULL && out != NULL);
	DOS_CHECK((size_t)config->model < DOS_CPU_MODEL_COUNT);
	if (block.p == NULL)
	{
		return DD_TOO_SMALL;
	}
	const size_t pad = (size_t)((align - ((uintptr_t)block.p & (align - 1))) & (align - 1));
	if (!machine_body(&body) || !dd_add_size(pad, body, &need) || !dd_add_size(need, config->scratch_size, &need) ||
	    need > block.len)
	{
		return DD_TOO_SMALL;
	}

	dos_machine* m = (dos_machine*)(void*)(block.p + pad);
	memset(m, 0, sizeof *m);
	scratch_init(&m->scratch, dos_slice_u8_sub(block, pad + body, config->scratch_size), config->alloc);
	m->block_size = block.len;

	// The power-on values. Everything not named here is zero.
	m->cpu.flags = 0x0202;
	m->cpu.segment_override = DOS_SEG_NONE;
	m->cpu_hz = 8000000;
	m->model = config->model;
	m->boot_memory_kb = 640;
	m->ram_end = 0xa0000;
	m->dos.config.version_major = config->version_major;
	m->dos.config.version_minor = config->version_minor;
	m->dos.current_drive = 2;
	m->dos.switch_char = '/';
	for (size_t i = 0; i < sizeof m->pit.channel / sizeof m->pit.channel[0]; ++i)
	{
		dos_pit_channel* channel = &m->pit.channel[i];
		channel->reload = 0xffff;
		channel->mode = 3;
		channel->access = 3;
		channel->gate = true;
		channel->counter = 0x10000;
	}
	m->pic.master.imr = 0xff;
	m->pic.master.base = 8;
	m->pic.slave.imr = 0xff;
	m->pic.slave.base = 8;
	m->kbd.status = 0x14;
	m->sound.volume = 100;
	for (size_t i = 0; i < DOS_OPL_OPERATORS; ++i)
	{
		m->sound.opl.ops[i].envelope = 96.0;
	}
	m->bios.equipment = 0x0021;
	m->bios.memory_kb = 640;
	m->bios.mouse.present = true;
	m->bios.mouse.visible = -1;
	m->bios.mouse.max_x = 639;
	m->bios.mouse.max_y = 199;
	m->bios.mouse.granularity_x = 8;
	m->bios.mouse.granularity_y = 8;
	m->vga.misc_output = 0x67;
	m->vga.mode = 3;
	m->vga.mapping = DOS_VGA_ODD_EVEN;
	m->vga.render_mode = DOS_VGA_RENDER_TEXT;
	m->vga.width = 720;
	m->vga.height = 400;
	m->vga.text_columns = 80;
	m->vga.text_rows = 25;
	m->vga.char_height = 16;
	m->vga.dac_mask = 0xff;
	m->vga.cursor_start = 14;
	m->vga.cursor_end = 15;
	m->vga.cursor_visible = true;
	m->vga.render_enabled = true;
	m->vga.dirty = true;

	dos_machine_reset(m);
	*out = m;
	return DD_OK;
}

dd_status dos_machine_create(const dos_machine_config* config, const dd_allocator* alloc, dos_machine** out)
{
	DOS_CHECK(alloc != NULL && out != NULL);
	const size_t size = dos_machine_size(config);
	if (size == SIZE_MAX)
	{
		return DD_TOO_LARGE;
	}
	uint8_t* block = (uint8_t*)dd_alloc(alloc, size);
	if (block == NULL)
	{
		return DD_NO_MEMORY;
	}
	dos_machine* m = NULL;
	const dd_status status = dos_machine_init(dos_slice_u8_make(block, size), config, &m);
	if (status != DD_OK)
	{
		dd_free(alloc, block, size);
		return status;
	}
	DOS_CHECK((uint8_t*)m == block);
	*out = m;
	return DD_OK;
}

void dos_machine_close(dos_machine* machine)
{
	if (machine == NULL)
	{
		return;
	}
	DOS_CHECK(machine->scratch.chunks == NULL);
	dos_close_host_resources(machine);
	machine->host = (dos_host){0};
	memset(machine->bios.drives, 0, sizeof machine->bios.drives);
}

void dos_machine_destroy(dos_machine* machine, const dd_allocator* alloc)
{
	if (machine == NULL)
	{
		return;
	}
	dos_machine_close(machine);
	dd_free(alloc, machine, machine->block_size);
}

/* ---- Settings ------------------------------------------------------------------------------------------------- */

void dos_machine_set_host(dos_machine* m, const dos_host* host)
{
	DOS_CHECK(host != NULL);
	if (host->file_open != NULL)
	{
		DOS_CHECK(host->file_create != NULL && host->file_close != NULL && host->file_read != NULL);
		DOS_CHECK(host->file_write != NULL && host->file_seek != NULL && host->file_delete != NULL);
		DOS_CHECK(host->file_rename != NULL && host->file_info != NULL && host->file_set_attributes != NULL);
		DOS_CHECK(host->find_first != NULL && host->find_next != NULL && host->find_close != NULL);
		DOS_CHECK(host->make_directory != NULL && host->remove_directory != NULL && host->directory_exists != NULL);
		DOS_CHECK(host->free_space != NULL && host->clock != NULL);
	}
	dos_close_host_resources(m);
	m->host = *host;
}

void dos_machine_set_cpu_model(dos_machine* m, dos_cpu_model model)
{
	DOS_CHECK((size_t)model < DOS_CPU_MODEL_COUNT);
	m->model = model;
}

void dos_machine_set_dos_version(dos_machine* m, uint8_t major, uint8_t minor)
{
	m->dos.config.version_major = major;
	m->dos.config.version_minor = minor;
}

dd_status dos_machine_set_environment(dos_machine* m, dd_view_string variables)
{
	dos_config* config = &m->dos.config;
	size_t total = 0;
	for (size_t i = 0; i < variables.len; ++i)
	{
		size_t size = 0;
		if (variables.p[i].len == 0)
		{
			return DD_INVALID_ARGUMENT;
		}
		if (!dd_add_size(variables.p[i].len, 1, &size) || !dd_add_size(total, size, &total) ||
		    total + 1 > sizeof config->environment)
		{
			return DD_TOO_LARGE;
		}
	}
	size_t length = 0;
	for (size_t i = 0; i < variables.len; ++i)
	{
		const dd_string variable = variables.p[i];
		if (variable.len != 0)
		{
			memcpy(config->environment + length, variable.p, variable.len);
		}
		config->environment[length + variable.len] = 0;
		length += variable.len + 1;
	}
	config->environment_length = length;
	return DD_OK;
}

void dos_machine_set_cpu_hz(dos_machine* m, uint32_t hz)
{
	m->cpu_hz = hz != 0 ? hz : 1;
}

uint32_t dos_machine_cpu_hz(const dos_machine* m)
{
	return m->cpu_hz;
}

void dos_machine_set_trace(dos_machine* m, bool trace)
{
	m->trace = trace;
}

void dos_machine_set_render_enabled(dos_machine* m, bool enabled)
{
	m->vga.render_enabled = enabled;
}

void dos_machine_set_audio_enabled(dos_machine* m, bool enabled)
{
	m->sound.enabled = enabled;
	m->sound.last_cycle = m->cycles;
}

/* ---- Running -------------------------------------------------------------------------------------------------- */

dd_status dos_machine_set_current_directory(dos_machine* m, dd_string dos_path)
{
	uint8_t path[192] = {0};
	const dd_string text = dos_resolve_path(m, dos_path, dos_slice_u8_make(path, sizeof path));
	const uint8_t letter = path[0];
	if (letter < 'A' || letter > 'C' || !dos_host_present(&m->host) || !m->host.directory_exists(m->host.ctx, text))
	{
		return DD_NOT_FOUND;
	}
	const size_t drive = (size_t)(letter - 'A');
	// DOS keeps 64 characters of a drive's current directory; a longer one is refused rather than cut to a directory
	// that does not exist.
	const dd_string directory = text.len > 3 ? dos_string_sub(text, 2, text.len - 2) : (dd_string)DD_STR("");
	if (directory.len >= sizeof m->dos.cwd[drive])
	{
		return DD_TOO_LARGE;
	}
	dos_string_buf cwd = dos_string_buf_make(dos_slice_u8_make((uint8_t*)m->dos.cwd[drive], sizeof m->dos.cwd[drive]));
	dos_string_buf_add(&cwd, directory);
	m->dos.current_drive = (uint8_t)drive;
	return DD_OK;
}

void dos_machine_fault(dos_machine* s, dd_status status, dd_string reason)
{
	if (s->error.text[0] == 0)
	{
		(void)dd_fail(&s->error, status, reason);
	}
	s->faulted = true;
	s->exited = true;
	s->exit_code = 255;
}

void dos_machine_reset(dos_machine* m)
{
	const dos_host host = m->host;
	const uint32_t cpu_hz = m->cpu_hz;
	const dos_cpu_model model = m->model;
	const bool trace = m->trace;
	const bool boot_mode = m->boot_mode;

	// Audio is the host's setting, not the machine's. Losing it here silences every program started from the shell
	// prompt.
	const bool audio_enabled = m->sound.enabled;
	const uint32_t volume = m->sound.volume;

	memset(m->memory, 0, sizeof m->memory);
	dos_cpu_reset(&m->cpu);
	dos_pit_reset(&m->pit);
	dos_pic_reset(&m->pic);
	dos_sound_reset(&m->sound);
	m->sound.enabled = audio_enabled;
	m->sound.volume = volume;
	// The keyboard controller's power-on state: zero, but for its status.
	memset(&m->kbd, 0, sizeof m->kbd);
	m->kbd.status = 0x14;
	m->cycles = 0;
	m->exited = false;
	m->exit_code = 0;
	m->faulted = false;
	memset(&m->error, 0, sizeof m->error);
	m->host = host;
	m->cpu_hz = cpu_hz;
	m->model = model;
	m->trace = trace;
	m->boot_mode = boot_mode;
	m->ram_end = boot_mode ? (uint32_t)m->boot_memory_kb * 1024 : 0xa0000;
	memset(&m->shell, 0, sizeof m->shell);

	// A far jump to itself at the reset vector, so a program that jumps to F000:FFF0 waits there rather than executing
	// rubbish. Boot mode puts the power-on callback in its place.
	m->memory[0xffff0] = 0xea;
	m->memory[0xffff1] = 0xf0;
	m->memory[0xffff2] = 0xff;
	m->memory[0xffff3] = 0x00;
	m->memory[0xffff4] = 0xf0;

	// Booted, the machine has the BIOS's vectors and nothing above them: the DOS it loads installs its own.
	const uint32_t vectors = boot_mode ? 0x20 : 0x80;
	for (uint32_t vector = 0; vector < vectors; ++vector)
	{
		dos_machine_install_vector(m, (uint8_t)vector);
	}

	dos_bios_reset(m);
	dos_vga_reset(&m->vga);
	dos_vga_set_mode(m, 3);
	if (boot_mode)
	{
		dos_close_host_resources(m);
		dos_bios_reset_pc(m);
		dos_cpu_set_cs(&m->cpu, 0xf000);
		m->cpu.ip = 0xfff0;
	}
	else
	{
		dos_reset(m);
	}

	// Unmask the timer and keyboard interrupts, as the BIOS leaves them.
	m->pic.master.imr = 0xfc;
	m->pic.slave.imr = 0xff;
	m->pit.channel[0].reload = 0; // 65536 ticks, the familiar 18.2 Hz
	m->pit.channel[0].counter = 0x10000;
	m->cpu.flags |= DOS_FLAG_IF;
}

// Copies the machine's reason into the caller's error, when there is one, and gives its status.
static dd_status machine_failed(const dos_machine* m, dd_error* error)
{
	if (error != NULL)
	{
		*error = m->error;
	}
	return m->error.status != DD_OK ? m->error.status : DD_MALFORMED;
}

dd_status dos_machine_load_program(dos_machine* m, dd_view_u8 image, dd_string dos_path, dd_string command_line,
                                   dd_error* error)
{
	m->boot_mode = false;
	dos_machine_reset(m);
	if (!dos_load_program(m, image, dos_path, command_line, &m->error))
	{
		m->exited = true;
		return machine_failed(m, error);
	}
	return DD_OK;
}

void dos_machine_start_shell(dos_machine* m)
{
	m->boot_mode = false;
	dos_machine_reset(m);
	dos_shell_start(m);
}

bool dos_machine_shell_active(const dos_machine* m)
{
	return m->shell.active;
}

bool dos_machine_program_running(const dos_machine* m)
{
	return m->shell.active && m->shell.program_running;
}

dd_string dos_machine_program_name(const dos_machine* m)
{
	size_t n = 0;
	while (n < sizeof m->shell.program && m->shell.program[n] != 0)
	{
		++n;
	}
	return dos_string_make((const uint8_t*)m->shell.program, n);
}

dd_status dos_machine_run_program(dos_machine* m, dd_string name, dd_string command_line)
{
	const dd_status status = dos_shell_run(m, name, command_line);
	// Typing the name would have brought the prompt back after a program that would not load; a host starting one
	// directly gets the same.
	if (status != DD_NOT_FOUND && m->shell.active && !m->shell.program_running)
	{
		dos_shell_prompt(m);
	}
	return status;
}

dd_status dos_machine_run_image(dos_machine* m, dd_view_u8 image, dd_string dos_path, dd_string command_line)
{
	const dd_status status = dos_shell_run_image(m, image, dos_path, command_line);
	if (m->shell.active && !m->shell.program_running)
	{
		dos_shell_prompt(m);
	}
	return status;
}

dd_status dos_machine_attach_drive(dos_machine* m, uint8_t number, const dos_drive* drive, dos_drive_geometry geometry,
                                   bool extensions)
{
	DOS_CHECK(drive != NULL);
	size_t index = 0;
	if (!dos_bios_drive_index(number, &index))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (dos_drive_present(drive) && (geometry.cylinders == 0 || geometry.heads == 0 || geometry.heads > 256 ||
	                                 geometry.sectors_per_track == 0 || geometry.sectors_per_track > 63))
	{
		return DD_INVALID_ARGUMENT;
	}
	// A drive's power-on state is all zero.
	dos_bios_drive* d = &m->bios.drives[index];
	memset(d, 0, sizeof *d);
	d->drive = *drive;
	d->geometry = geometry;
	d->extensions = extensions && (number & 0x80) != 0;
	return DD_OK;
}

dd_status dos_machine_power_on(dos_machine* m, uint8_t number, dd_error* error)
{
	m->boot_mode = true;
	m->bios.boot_drive = number;
	dos_machine_reset(m);
	return dos_bios_bootstrap(m) ? DD_OK : machine_failed(m, error);
}

dd_status dos_machine_set_memory_kb(dos_machine* m, uint32_t kb)
{
	if (kb < 32 || kb > 640)
	{
		return DD_INVALID_ARGUMENT;
	}
	m->boot_memory_kb = (uint16_t)kb;
	return DD_OK;
}

uint32_t dos_machine_cycles_per_frame(const dos_machine* m)
{
	return m->cpu_hz / 60;
}

uint64_t dos_machine_cycles(const dos_machine* m)
{
	return m->cycles;
}

uint64_t dos_machine_step(dos_machine* m)
{
	if (m->exited)
	{
		return 0;
	}
	const uint64_t cost = (uint64_t)dos_cpu_step(m);
	m->cycles += cost;
	m->pit.pending += cost;
	if (m->pit.pending >= m->pit.due)
	{
		dos_pit_sync(m);
	}
	return cost;
}

uint64_t dos_machine_instructions(const dos_machine* m)
{
	return m->cpu.instructions;
}

uint64_t dos_machine_exec(dos_machine* m, uint64_t budget)
{
	// With the shell at its prompt there is no program to run, so the CPU is left alone and only the clock moves on,
	// for the cursor blink. The keyboard still has to be serviced, though: nothing is executing the BIOS INT 9 handler
	// that would normally translate a scancode.
	if (m->shell.active && !m->shell.program_running)
	{
		while (m->kbd.queue_count > 0)
		{
			dos_bios_keyboard_interrupt(m);
		}
		dos_shell_tick(m);
		m->cycles += budget;
		dos_vga_render(m);
		draw_mouse_pointer(m);
		return budget;
	}

	uint64_t spent = 0;
	bool rendered = false;

	// Sample the picture at the *last* emulated retrace inside this budget. A program that waits for retrace before
	// drawing has finished by then, and taking the last one rather than the first stops the frame the host shows ageing
	// by a variable amount when the budget spans two retraces.
	const uint64_t frame_cycles = m->cpu_hz >= 70 ? m->cpu_hz / 70 : 1;
	const uint64_t retrace = frame_cycles - frame_cycles / 20;
	const uint64_t end = m->cycles + budget;
	uint64_t render_at = (end / frame_cycles) * frame_cycles + retrace;
	// A budget shorter than a frame may hold no retrace at all; then the picture is taken at the end rather than on the
	// first instruction.
	while (render_at > end && render_at >= frame_cycles)
	{
		render_at -= frame_cycles;
	}
	if (render_at <= m->cycles || render_at > end)
	{
		render_at = UINT64_MAX;
	}

	while (spent < budget && !m->exited)
	{
		const uint64_t cost = (uint64_t)dos_cpu_step(m);
		m->cycles += cost;
		spent += cost;
		m->pit.pending += cost;
		if (m->pit.pending >= m->pit.due)
		{
			dos_pit_sync(m);
		}
		if (!rendered && m->cycles >= render_at)
		{
			dos_vga_render(m);
			rendered = true;
		}
	}

	if (m->exited && m->shell.active && m->shell.program_running)
	{
		dos_shell_program_finished(m);
		rendered = false;
	}
	if (!rendered)
	{
		dos_vga_render(m);
	}
	draw_mouse_pointer(m);
	return spent;
}

bool dos_machine_exited(const dos_machine* m)
{
	return m->exited;
}

uint8_t dos_machine_exit_code(const dos_machine* m)
{
	return m->exit_code;
}

bool dos_machine_faulted(const dos_machine* m)
{
	return m->faulted;
}

const dd_error* dos_machine_error(const dos_machine* m)
{
	return &m->error;
}

/* ---- What it shows and plays ---------------------------------------------------------------------------------- */

static size_t picture_pixels(const dos_machine* m)
{
	const size_t pixels = (size_t)m->vga.width * m->vga.height;
	DOS_CHECK(m->vga.width <= DOS_VGA_MAX_WIDTH && m->vga.height <= DOS_VGA_MAX_HEIGHT);
	return pixels;
}

dd_view_u32 dos_machine_framebuffer(const dos_machine* m)
{
	dd_view_u32 view;
	view.len = picture_pixels(m);
	view.p = view.len != 0 ? m->vga.framebuffer : NULL;
	return view;
}

dd_image_view dos_machine_picture(const dos_machine* m)
{
	dd_image_view view;
	memset(&view, 0, sizeof view);
	if (picture_pixels(m) == 0)
	{
		return view;
	}
	// The picture is at most DOS_VGA_MAX_WIDTH x MAX_HEIGHT, which dd.h's signed dimensions hold.
	view.pixels = (const uint8_t*)m->vga.framebuffer;
	view.stride = (ptrdiff_t)m->vga.width * 4;
	view.width = (int32_t)m->vga.width;
	view.height = (int32_t)m->vga.height;
	view.format = DD_PIXEL_BGRX8;
	view.orientation = DD_ORIENTATION_TOP_LEFT;
	return view;
}

int32_t dos_machine_width(const dos_machine* m)
{
	return (int32_t)m->vga.width;
}

int32_t dos_machine_height(const dos_machine* m)
{
	return (int32_t)m->vga.height;
}

void dos_machine_video(const dos_machine* m, dos_video_info* out)
{
	const dos_vga_state* v = &m->vga;
	const uint8_t page = v->page < 8 ? v->page : 0;
	memset(out, 0, sizeof *out);
	out->width = (int32_t)v->width;
	out->height = (int32_t)v->height;
	out->columns = v->text_columns;
	out->rows = v->text_rows;
	out->mode = v->mode;
	out->page = page;
	out->cursor_column = v->cursor_x[page];
	out->cursor_row = v->cursor_y[page];
	out->text = v->render_mode == DOS_VGA_RENDER_TEXT;
	out->cursor_visible = v->cursor_visible;
}

// Writes the text screen into out, as far as out holds it, and gives the length of the text: empty out measures it. A
// row's spaces are written before the row's end is known and then cut, so they may land in out past the text.
static size_t text_screen(const dos_machine* m, dd_slice_u8 out)
{
	const dos_vga_state* v = &m->vga;
	size_t written = 0;
	for (uint32_t row = 0; row < v->text_rows; ++row)
	{
		size_t line_end = written;
		for (uint32_t column = 0; column < v->text_columns; ++column)
		{
			const uint32_t cell = (v->display_start + row * v->text_columns + column) & (DOS_VGA_PLANE_SIZE - 1);
			const uint8_t ch = v->mem[cell * 4];
			if (written < out.len)
			{
				// NOLINTNEXTLINE(clang-analyzer-core.NullDereference): measuring passes {NULL, 0}, so nothing fits.
				out.p[written] = (uint8_t)((ch >= 32 && ch < 127) ? ch : (ch == 0 ? ' ' : '.'));
			}
			++written;
			if (ch > 32)
			{
				line_end = written;
			}
		}
		written = line_end;
		if (written < out.len)
		{
			out.p[written] = '\n';
		}
		++written;
	}
	return written;
}

dd_status dos_machine_text_screen(const dos_machine* m, dd_slice_u8 out, size_t* length)
{
	const size_t text = text_screen(m, dos_slice_u8_make(NULL, 0));
	if (out.len < text + 1)
	{
		*length = text + 1;
		return DD_TOO_SMALL;
	}
	// Only the text and its zero byte are written: the spaces cut from a row never land past them.
	(void)text_screen(m, dos_slice_u8_sub(out, 0, text + 1));
	out.p[text] = 0;
	*length = text;
	return DD_OK;
}

void dos_machine_generate_audio(dos_machine* m, dd_slice_i16 out)
{
	dos_sound_render(m, out);
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

void dos_machine_key_down(dos_machine* m, dos_machine_key key)
{
	const uint8_t code = key_scancode(key);
	if (code != 0)
	{
		dos_kbd_push_scancode(m, code);
	}
}

void dos_machine_key_up(dos_machine* m, dos_machine_key key)
{
	const uint8_t code = key_scancode(key);
	if (code != 0)
	{
		dos_kbd_push_scancode(m, (uint8_t)(code | 0x80));
	}
}

void dos_machine_push_key(dos_machine* m, uint8_t scancode, uint8_t character)
{
	dos_bios_push_key(m, scancode, character);
}

void dos_machine_mouse_move(dos_machine* m, int32_t x, int32_t y)
{
	dos_mouse_state* mouse = &m->bios.mouse;
	const int32_t span_x = mouse->max_x - mouse->min_x + 1;
	const int32_t span_y = mouse->max_y - mouse->min_y + 1;
	// The picture is at most DOS_VGA_MAX_WIDTH x MAX_HEIGHT, signed as the mouse's units are.
	const int32_t width = m->vga.width > 0 ? (int32_t)m->vga.width : 1;
	const int32_t height = m->vga.height > 0 ? (int32_t)m->vga.height : 1;
	const int32_t nx = mouse->min_x + x * span_x / width;
	const int32_t ny = mouse->min_y + y * span_y / height;
	mouse->delta_x += (nx - mouse->x) * mouse->granularity_x / 8;
	mouse->delta_y += (ny - mouse->y) * mouse->granularity_y / 8;
	mouse->x = nx < mouse->min_x ? mouse->min_x : (nx > mouse->max_x ? mouse->max_x : nx);
	mouse->y = ny < mouse->min_y ? mouse->min_y : (ny > mouse->max_y ? mouse->max_y : ny);
}

void dos_machine_mouse_button(dos_machine* m, uint32_t button, bool down)
{
	dos_mouse_state* mouse = &m->bios.mouse;
	if (button > 2)
	{
		return;
	}
	const uint32_t bit = UINT32_C(1) << button;
	if (down)
	{
		mouse->buttons |= bit;
		++mouse->press_count[button];
		mouse->press_x[button] = mouse->x;
		mouse->press_y[button] = mouse->y;
	}
	else
	{
		mouse->buttons &= ~bit;
		++mouse->release_count[button];
		mouse->release_x[button] = mouse->x;
		mouse->release_y[button] = mouse->y;
	}
}

void dos_machine_mouse(const dos_machine* m, dos_mouse_info* out)
{
	const dos_mouse_state* mouse = &m->bios.mouse;
	out->x = mouse->x;
	out->y = mouse->y;
	out->buttons = mouse->buttons & 7u;
	out->visible = mouse->present && mouse->visible >= 0;
}

/* ---- Guest memory --------------------------------------------------------------------------------------------- */

static bool memory_range(uint32_t address, size_t len)
{
	return address <= DOS_MEMORY_SIZE && len <= (size_t)(DOS_MEMORY_SIZE - address);
}

dd_status dos_machine_read_memory(const dos_machine* m, uint32_t address, dd_slice_u8 out)
{
	if (!memory_range(address, out.len))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (out.len != 0)
	{
		memcpy(out.p, m->memory + address, out.len);
	}
	return DD_OK;
}

dd_status dos_machine_write_memory(dos_machine* m, uint32_t address, dd_view_u8 data)
{
	if (!memory_range(address, data.len))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (data.len != 0)
	{
		memcpy(m->memory + address, data.p, data.len);
	}
	return DD_OK;
}
