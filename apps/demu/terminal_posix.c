/* libdos by Zac Walker
 *
 * A POSIX terminal as the DOS console. Once a program reads the console, or asks whether it has a key, the terminal
 * goes into raw mode: each key arrives as it is pressed - which is how DOS's input status sees one - Enter as CR and
 * Ctrl+Z as itself, and nothing is echoed. A read still gets a line at a time, edited and echoed here as the Windows
 * console does it, ending CR LF; Ctrl+C and Ctrl+\ still end demu. The terminal is put back however demu ends: when
 * the runner is done, and on a signal that ends or stops it. FENCED: termios, signals and the descriptors' own calls;
 * CMake builds this everywhere but Windows, which has terminal_win.c. */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "terminal.h"

#include <errno.h>
#include <signal.h>
#include <string.h>

#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

enum
{
	/* The longest line a read takes from the terminal, its CR LF included: keys past it are not taken. */
	LINE_MAX_BYTES = 4096,
	ENDING_SIGNALS = 9
};

/* What the terminal was before raw mode. The signal handlers read these, so they are plain data. */
static struct termios original;
static volatile sig_atomic_t raw = 0;
static volatile sig_atomic_t raw_after_stop = 0;

static const int ending_signals[ENDING_SIGNALS] = {SIGHUP,  SIGINT, SIGQUIT, SIGTERM, SIGABRT,
                                                   SIGSEGV, SIGBUS, SIGFPE,  SIGILL};
static struct sigaction ending_before[ENDING_SIGNALS];
static struct sigaction stop_before;
static struct sigaction stop_action;
static bool handled = false;

/* The line being read, and what is left of the last one for the reads after it. */
static char line[LINE_MAX_BYTES];
static size_t line_length = 0;
static char pending[LINE_MAX_BYTES];
static size_t pending_length = 0;
static size_t pending_at = 0;

static void restore_terminal(void)
{
	if (raw == 0)
	{
		return;
	}
	(void)tcsetattr(STDIN_FILENO, TCSANOW, &original);
	raw = 0;
}

static void apply_raw_mode(void)
{
	struct termios mode = original;
	mode.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INLCR | IGNCR | ISTRIP | IXON | PARMRK);
	mode.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ECHONL | IEXTEN);
	mode.c_cflag |= CS8;
	mode.c_cc[VMIN] = 1;
	mode.c_cc[VTIME] = 0;
	/* Ctrl+Z is DOS's end of file rather than a stop. */
	mode.c_cc[VSUSP] = _POSIX_VDISABLE;
	if (tcsetattr(STDIN_FILENO, TCSANOW, &mode) == 0)
	{
		raw = 1;
	}
}

/* A signal that ends the process puts the terminal back, then carries on as it would have: the disposition there was
   before, and the signal again. */
static void on_ending_signal(int number)
{
	restore_terminal();
	for (size_t i = 0; i < ENDING_SIGNALS; ++i)
	{
		if (ending_signals[i] == number)
		{
			(void)sigaction(number, &ending_before[i], NULL);
		}
	}
	(void)raise(number);
}

/* Stopped, the terminal is the shell's again; continued, it is raw again. */
static void on_stop(int number)
{
	raw_after_stop = raw;
	restore_terminal();
	(void)sigaction(number, &stop_before, NULL);
	(void)raise(number);
}

static void on_continue(int number)
{
	(void)number;
	if (raw_after_stop != 0)
	{
		apply_raw_mode();
	}
	raw_after_stop = 0;
	(void)sigaction(SIGTSTP, &stop_action, NULL);
}

static void enter_raw_mode(void)
{
	if (raw != 0 || !isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &original) != 0)
	{
		return;
	}
	if (!handled)
	{
		handled = true;
		struct sigaction action;
		memset(&action, 0, sizeof action);
		(void)sigemptyset(&action.sa_mask);
		action.sa_handler = on_ending_signal;
		for (size_t i = 0; i < ENDING_SIGNALS; ++i)
		{
			(void)sigaction(ending_signals[i], &action, &ending_before[i]);
		}
		stop_action = action;
		stop_action.sa_handler = on_stop;
		(void)sigaction(SIGTSTP, &stop_action, &stop_before);
		action.sa_handler = on_continue;
		(void)sigaction(SIGCONT, &action, NULL);
	}
	apply_raw_mode();
}

static void write_all(int descriptor, dd_view_u8 data)
{
	size_t done = 0;
	while (done < data.len)
	{
		const ssize_t put = write(descriptor, data.p + done, data.len - done);
		if (put < 0 && errno == EINTR)
		{
			continue;
		}
		if (put <= 0)
		{
			return;
		}
		done += (size_t)put;
	}
}

/* What the terminal shows of the line being typed, which is where the output goes if it can, and where the errors go
   if not. */
static void echo(const char* text)
{
	const dd_view_u8 bytes = dd_string_bytes(dd_string_cstr(text));
	if (isatty(STDOUT_FILENO) != 0)
	{
		write_all(STDOUT_FILENO, bytes);
	}
	else if (isatty(STDERR_FILENO) != 0)
	{
		write_all(STDERR_FILENO, bytes);
	}
}

/* A key from the terminal, into *key: false at the end of the input. */
static bool next_key(uint8_t* key)
{
	for (;;)
	{
		const ssize_t got = read(STDIN_FILENO, key, 1);
		if (got == 1)
		{
			return true;
		}
		if (got < 0 && errno == EINTR)
		{
			continue;
		}
		return false;
	}
}

/* An arrow or a function key sends several bytes at once; a lone Esc one. */
static bool more_waiting(void)
{
	struct pollfd input;
	memset(&input, 0, sizeof input);
	input.fd = STDIN_FILENO;
	input.events = POLLIN;
	return poll(&input, 1, 0) > 0 && (input.revents & POLLIN) != 0;
}

static void erase(void)
{
	echo((uint8_t)line[line_length - 1] < 0x20 ? "\b\b  \b\b" : "\b \b");
	--line_length;
}

/* One line, as the Windows console's line input makes it: Backspace takes a character back, Esc the whole line, a key
   that sends a sequence does nothing, and Enter ends it with CR LF. False at the end of the input: Ctrl+D on an empty
   line, as at a shell. */
static bool read_line(void)
{
	line_length = 0;
	for (;;)
	{
		uint8_t key = 0;
		if (!next_key(&key) || (key == 4 && line_length == 0))
		{
			return line_length != 0;
		}
		if (key == '\r' || key == '\n')
		{
			echo("\r\n");
			line[line_length++] = '\r';
			line[line_length++] = '\n';
			return true;
		}
		if (key == 0x7f || key == 0x08)
		{
			if (line_length != 0)
			{
				erase();
			}
			continue;
		}
		if (key == 0x1b)
		{
			if (!more_waiting())
			{
				while (line_length != 0)
				{
					erase();
				}
				continue;
			}
			/* CSI or SS3, ended by a byte from @ to ~; Alt and a key is two. */
			uint8_t next = 0;
			if (next_key(&next) && (next == '[' || next == 'O'))
			{
				while (more_waiting())
				{
					uint8_t part = 0;
					if (!next_key(&part) || (part >= 0x40 && part <= 0x7e))
					{
						break;
					}
				}
			}
			continue;
		}
		/* Room is kept for the CR LF that ends the line. */
		if (line_length + 2 >= sizeof line)
		{
			continue;
		}
		line[line_length++] = (char)key;
		const char shown[3] = {(char)(key < 0x20 ? '^' : key), (char)(key < 0x20 ? key + '@' : 0), '\0'};
		echo(shown);
	}
}

void demu_terminal_open(void)
{
}

void demu_terminal_close(void)
{
	restore_terminal();
}

size_t demu_terminal_read(dd_slice_u8 data)
{
	if (data.len == 0)
	{
		return 0;
	}
	if (!isatty(STDIN_FILENO))
	{
		ssize_t got = 0;
		do
		{
			got = read(STDIN_FILENO, data.p, data.len);
		} while (got < 0 && errno == EINTR);
		return got > 0 ? (size_t)got : 0;
	}
	if (pending_at == pending_length)
	{
		enter_raw_mode();
		if (!read_line())
		{
			return 0;
		}
		memcpy(pending, line, line_length);
		pending_length = line_length;
		pending_at = 0;
	}
	const size_t left = pending_length - pending_at;
	const size_t count = left < data.len ? left : data.len;
	memcpy(data.p, pending + pending_at, count);
	pending_at += count;
	return count;
}

bool demu_terminal_ready(void)
{
	if (pending_at != pending_length)
	{
		return true;
	}
	struct stat status;
	memset(&status, 0, sizeof status);
	if (fstat(STDIN_FILENO, &status) != 0)
	{
		return false;
	}
	if (S_ISREG(status.st_mode))
	{
		const off_t at = lseek(STDIN_FILENO, 0, SEEK_CUR);
		return at >= 0 && at < status.st_size;
	}
	enter_raw_mode();
	int waiting = 0;
	return ioctl(STDIN_FILENO, FIONREAD, &waiting) == 0 && waiting > 0;
}

bool demu_terminal_is_device(uint16_t handle)
{
	return isatty((int)handle) != 0;
}
