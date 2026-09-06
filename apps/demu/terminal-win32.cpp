// libdos by Zac Walker
//
// The Windows console as the DOS console: binary streams, so a program's CR LF
// does not become CR CR LF, and the console's own line input.

#include "terminal.h"

#include <windows.h>

#include <conio.h>
#include <fcntl.h>
#include <io.h>

terminal::terminal()
{
	// Byte for byte both ways: a program's CR LF must not become CR CR LF.
	_setmode(0, _O_BINARY);
	_setmode(1, _O_BINARY);
	_setmode(2, _O_BINARY);
}

terminal::~terminal() = default;

void terminal::write(int handle, const uint8_t* data, int length)
{
	_write(handle == 2 ? 2 : 1, data, unsigned(length));
}

int terminal::read(uint8_t* data, int length)
{
	if (length <= 0) return 0;
	const int got = _read(0, data, unsigned(length));
	return got > 0 ? got : 0;
}

bool terminal::ready()
{
	const HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
	switch (GetFileType(input))
	{
	case FILE_TYPE_CHAR: return _isatty(0) != 0 && _kbhit() != 0;
	case FILE_TYPE_PIPE:
	{
		DWORD available = 0;
		return PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr) && available > 0;
	}
	case FILE_TYPE_DISK:
	{
		LARGE_INTEGER at = {};
		LARGE_INTEGER size = {};
		return SetFilePointerEx(input, LARGE_INTEGER{}, &at, FILE_CURRENT) && GetFileSizeEx(input, &size) &&
		       at.QuadPart < size.QuadPart;
	}
	default: return false;
	}
}

bool terminal::is_device(int handle)
{
	return _isatty(handle) != 0;
}
