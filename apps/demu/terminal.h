#pragma once

// libdos by Zac Walker
//
// The terminal demu's program runner gives a DOS program as its console:
// standard input, output and error, byte for byte. terminal-win32.cpp has the
// Windows console's; terminal-posix.cpp a POSIX terminal's, which goes into
// raw mode once the program first reads it and is put back however demu ends.

#include <cstdint>

class terminal
{
public:
	terminal();
	// NOLINTNEXTLINE(performance-trivially-destructible): a POSIX terminal's puts the terminal back
	~terminal();
	terminal(const terminal&) = delete;
	terminal& operator=(const terminal&) = delete;

	// To the error stream for handle 2, to the output otherwise.
	void write(int handle, const uint8_t* data, int length);

	// Up to `length` bytes of input, 0 at its end. A terminal gives a line at
	// a time, as the Windows console does: edited, echoed, and ending CR LF.
	int read(uint8_t* data, int length);

	// Whether a read would have something now without waiting: a key pressed
	// at a terminal, or bytes still to come from a file or a pipe.
	bool ready();

	// Whether a standard handle is a terminal rather than a file or a pipe.
	bool is_device(int handle);
};
