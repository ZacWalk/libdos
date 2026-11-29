// libdos by Zac Walker
//
// A POSIX terminal as the DOS console. Once a program reads the console, or
// asks whether it has a key, the terminal goes into raw mode: each key arrives
// as it is pressed - which is how DOS's input status sees one - Enter as CR and
// Ctrl+Z as itself, and nothing is echoed. A read still gets a line at a time,
// edited and echoed here as the Windows console does it, ending CR LF; Ctrl+C
// and Ctrl+\ still end demu. The terminal is put back however demu ends: when
// the runner is done, at exit, and on a signal that ends or stops it.

#include "terminal.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>

#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

namespace
{
	// What the terminal was before raw mode. The signal handlers read these,
	// so they are plain data.
	termios original = {};
	volatile sig_atomic_t raw = 0;
	volatile sig_atomic_t raw_after_stop = 0;

	const int ending_signals[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGABRT, SIGSEGV, SIGBUS, SIGFPE, SIGILL};
	struct sigaction ending_before[std::size(ending_signals)] = {};
	struct sigaction stop_before = {};
	struct sigaction stop_action = {};
	bool handled = false;

	// What is left of the last line read, for the reads after it.
	std::string pending;

	void restore_terminal()
	{
		if (raw == 0) return;
		tcsetattr(STDIN_FILENO, TCSANOW, &original);
		raw = 0;
	}

	void apply_raw_mode()
	{
		termios mode = original;
		mode.c_iflag &= ~tcflag_t(BRKINT | ICRNL | INLCR | IGNCR | ISTRIP | IXON | PARMRK);
		mode.c_lflag &= ~tcflag_t(ICANON | ECHO | ECHONL | IEXTEN);
		mode.c_cflag |= CS8;
		mode.c_cc[VMIN] = 1;
		mode.c_cc[VTIME] = 0;
		// Ctrl+Z is DOS's end of file rather than a stop.
		mode.c_cc[VSUSP] = _POSIX_VDISABLE;
		if (tcsetattr(STDIN_FILENO, TCSANOW, &mode) == 0) raw = 1;
	}

	// A signal that ends the process puts the terminal back, then carries on
	// as it would have: the disposition there was before, and the signal again.
	void on_ending_signal(int number)
	{
		restore_terminal();
		for (size_t i = 0; i < std::size(ending_signals); ++i)
			if (ending_signals[i] == number) sigaction(number, &ending_before[i], nullptr);
		raise(number);
	}

	// Stopped, the terminal is the shell's again; continued, it is raw again.
	void on_stop(int number)
	{
		raw_after_stop = raw;
		restore_terminal();
		sigaction(number, &stop_before, nullptr);
		raise(number);
	}

	void on_continue(int)
	{
		if (raw_after_stop != 0) apply_raw_mode();
		raw_after_stop = 0;
		sigaction(SIGTSTP, &stop_action, nullptr);
	}

	void enter_raw_mode()
	{
		if (raw != 0 || !isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &original) != 0) return;
		if (!handled)
		{
			handled = true;
			struct sigaction action = {};
			sigemptyset(&action.sa_mask);
			action.sa_handler = on_ending_signal;
			for (size_t i = 0; i < std::size(ending_signals); ++i)
				sigaction(ending_signals[i], &action, &ending_before[i]);
			stop_action = action;
			stop_action.sa_handler = on_stop;
			sigaction(SIGTSTP, &stop_action, &stop_before);
			action.sa_handler = on_continue;
			sigaction(SIGCONT, &action, nullptr);
			std::atexit(restore_terminal);
		}
		apply_raw_mode();
	}

	void write_all(int handle, const char* data, size_t length)
	{
		while (length > 0)
		{
			const ssize_t put = ::write(handle, data, length);
			if (put < 0 && errno == EINTR) continue;
			if (put <= 0) return;
			data += put;
			length -= size_t(put);
		}
	}

	// What the terminal shows of the line being typed, which is where the
	// output goes if it can, and where the errors go if not.
	void echo(const char* text)
	{
		const int screen = isatty(STDOUT_FILENO) ? STDOUT_FILENO : (isatty(STDERR_FILENO) ? STDERR_FILENO : -1);
		if (screen >= 0) write_all(screen, text, std::strlen(text));
	}

	// A key from the terminal, or -1 at the end of the input.
	int next_key()
	{
		for (;;)
		{
			unsigned char key = 0;
			const ssize_t got = ::read(STDIN_FILENO, &key, 1);
			if (got == 1) return key;
			if (got < 0 && errno == EINTR) continue;
			return -1;
		}
	}

	// An arrow or a function key sends several bytes at once; a lone Esc one.
	bool more_waiting()
	{
		pollfd input = {STDIN_FILENO, POLLIN, 0};
		return poll(&input, 1, 0) > 0 && (input.revents & POLLIN) != 0;
	}

	// One line, as the Windows console's line input makes it: Backspace takes
	// a character back, Esc the whole line, a key that sends a sequence does
	// nothing, and Enter ends it with CR LF. False at the end of the input:
	// Ctrl+D on an empty line, as at a shell.
	bool read_line(std::string& line)
	{
		line.clear();
		const auto erase = [&line]
		{
			echo(static_cast<unsigned char>(line.back()) < 0x20 ? "\b\b  \b\b" : "\b \b");
			line.pop_back();
		};
		for (;;)
		{
			const int key = next_key();
			if (key < 0 || (key == 4 && line.empty())) return !line.empty();
			if (key == '\r' || key == '\n')
			{
				echo("\r\n");
				line += "\r\n";
				return true;
			}
			if (key == 0x7f || key == 0x08)
			{
				if (!line.empty()) erase();
				continue;
			}
			if (key == 0x1b)
			{
				if (!more_waiting())
				{
					while (!line.empty()) erase();
					continue;
				}
				// CSI or SS3, ended by a byte from @ to ~; Alt and a key is two.
				const int next = next_key();
				if (next == '[' || next == 'O')
				{
					while (more_waiting())
					{
						const int part = next_key();
						if (part < 0 || (part >= 0x40 && part <= 0x7e)) break;
					}
				}
				continue;
			}
			line += char(key);
			const char shown[3] = {key < 0x20 ? '^' : char(key), key < 0x20 ? char(key + '@') : '\0', '\0'};
			echo(shown);
		}
	}
}

terminal::terminal() = default;

terminal::~terminal()
{
	restore_terminal();
}

void terminal::write(int handle, const uint8_t* data, int length)
{
	write_all(handle == 2 ? STDERR_FILENO : STDOUT_FILENO, reinterpret_cast<const char*>(data), size_t(length));
}

int terminal::read(uint8_t* data, int length)
{
	if (length <= 0) return 0;
	if (!isatty(STDIN_FILENO))
	{
		ssize_t got = 0;
		do got = ::read(STDIN_FILENO, data, size_t(length));
		while (got < 0 && errno == EINTR);
		return got > 0 ? int(got) : 0;
	}
	if (pending.empty())
	{
		enter_raw_mode();
		fflush(stdout);
		if (!read_line(pending)) return 0;
	}
	const size_t count = pending.copy(reinterpret_cast<char*>(data), size_t(length));
	pending.erase(0, count);
	return int(count);
}

bool terminal::ready()
{
	if (!pending.empty()) return true;
	struct stat status = {};
	if (fstat(STDIN_FILENO, &status) != 0) return false;
	if (S_ISREG(status.st_mode))
	{
		const off_t at = lseek(STDIN_FILENO, 0, SEEK_CUR);
		return at >= 0 && at < status.st_size;
	}
	enter_raw_mode();
	int waiting = 0;
	return ioctl(STDIN_FILENO, FIONREAD, &waiting) == 0 && waiting > 0;
}

bool terminal::is_device(int handle)
{
	return isatty(handle) != 0;
}
