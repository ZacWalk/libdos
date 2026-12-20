/* libdos by Zac Walker
 *
 * The Windows console as the DOS console: input read byte for byte, so a program's CR LF stays as it is, and the
 * console's own line input, which edits and echoes a line and ends it with CR LF. FENCED: the Windows calls the
 * terminal needs; CMake builds this on Windows and terminal_posix.c elsewhere. */

#include "terminal.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <conio.h>
#include <io.h>

void demu_terminal_open(void)
{
	/* Nothing to set: input is read from the handle itself, and output goes through sys, both byte for byte. */
}

void demu_terminal_close(void)
{
}

size_t demu_terminal_read(dd_slice_u8 data)
{
	if (data.len == 0)
	{
		return 0;
	}
	const DWORD want = data.len < 0x7fffffffu ? (DWORD)data.len : 0x7fffffffu;
	DWORD got = 0;
	if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), data.p, want, &got, NULL))
	{
		return 0;
	}
	return (size_t)got;
}

bool demu_terminal_ready(void)
{
	const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
	switch (GetFileType(input))
	{
	case FILE_TYPE_CHAR: return _isatty(0) != 0 && _kbhit() != 0;
	case FILE_TYPE_PIPE:
	{
		DWORD available = 0;
		return PeekNamedPipe(input, NULL, 0, NULL, &available, NULL) && available > 0;
	}
	case FILE_TYPE_DISK:
	{
		LARGE_INTEGER zero;
		LARGE_INTEGER at;
		LARGE_INTEGER size;
		zero.QuadPart = 0;
		at.QuadPart = 0;
		size.QuadPart = 0;
		return SetFilePointerEx(input, zero, &at, FILE_CURRENT) && GetFileSizeEx(input, &size) &&
		       at.QuadPart < size.QuadPart;
	}
	default: return false;
	}
}

bool demu_terminal_is_device(uint16_t handle)
{
	return _isatty((int)handle) != 0;
}
