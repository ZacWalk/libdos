/* libdos by Zac Walker
 *
 * The emulator's calls through the optional entries of the host table. Each one does what its entry's contract says
 * when the host left the entry null. */

#include "host-calls.h"

/* A read that fails ends the copy, as the end of the file does. */
static dd_status copy_through(const dos_host* h, uint32_t source, uint32_t target)
{
	uint8_t buffer[4096];
	for (;;)
	{
		size_t got = 0;
		size_t put = 0;
		if (h->file_read(h->ctx, source, dd_slice_u8_make(buffer, sizeof buffer), &got) != DD_OK || got == 0)
		{
			return DD_OK;
		}
		const dd_status written = h->file_write(h->ctx, target, dd_view_u8_make(buffer, got), &put);
		if (written != DD_OK)
		{
			return written;
		}
		if (put != got)
		{
			return DD_IO;
		}
	}
}

dd_status dos_host_copy_file(const dos_host* h, dd_string from, dd_string to)
{
	if (h->file_copy != NULL)
	{
		return h->file_copy(h->ctx, from, to);
	}
	uint32_t source = 0;
	const dd_status opened = h->file_open(h->ctx, from, DOS_OPEN_READ, &source);
	if (opened != DD_OK)
	{
		return opened;
	}
	uint32_t target = 0;
	const dd_status created = h->file_create(h->ctx, to, 0, &target);
	if (created != DD_OK)
	{
		h->file_close(h->ctx, source);
		return created;
	}
	const dd_status copied = copy_through(h, source, target);
	h->file_close(h->ctx, source);
	h->file_close(h->ctx, target);
	return copied;
}

dd_status dos_host_truncate(const dos_host* h, uint32_t handle)
{
	return h->file_truncate != NULL ? h->file_truncate(h->ctx, handle) : DD_UNSUPPORTED;
}

bool dos_host_console_write(const dos_host* h, uint16_t handle, dd_view_u8 data)
{
	return h->console_write != NULL && h->console_write(h->ctx, handle, data);
}

dd_status dos_host_console_read(const dos_host* h, dd_slice_u8 data, size_t* got)
{
	*got = 0;
	return h->console_read != NULL ? h->console_read(h->ctx, data, got) : DD_UNSUPPORTED;
}

bool dos_host_console_owned(const dos_host* h)
{
	size_t got = 0;
	return dos_host_present(h) && dos_host_console_read(h, dd_slice_u8_make(NULL, 0), &got) == DD_OK;
}

bool dos_host_console_ready(const dos_host* h)
{
	return h->console_ready != NULL && h->console_ready(h->ctx);
}

bool dos_host_console_is_device(const dos_host* h, uint16_t handle)
{
	return h->console_is_device == NULL || h->console_is_device(h->ctx, handle);
}

dd_status dos_host_run_native(const dos_host* h, dd_string name, dd_string tail, dd_string directory,
                              uint8_t* exit_code)
{
	return h->run_native != NULL ? h->run_native(h->ctx, name, tail, directory, exit_code) : DD_NOT_FOUND;
}

void dos_host_trace(const dos_host* h, dd_string text)
{
	if (h->trace != NULL)
	{
		h->trace(h->ctx, text);
	}
}

void dos_host_video_text(const dos_host* h, uint8_t character)
{
	if (h->video_text != NULL)
	{
		h->video_text(h->ctx, character);
	}
}
