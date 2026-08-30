// libdos by Zac Walker
//
// demu as a program runner, the way the original demu of dos4z ran the 1988
// MS-DOS build tools:
//
//     demu [options] program [arguments]
//
// The program runs headlessly to its end, with its console on stdin, stdout
// and stderr and its exit code returned. A directory on the host is drive C:
// and nothing outside it can be reached; the environment variables a build
// tool reads are passed in with their paths moved onto that drive.

#include "cli.h"
#include "lib-omf.h"
#include "terminal.h"

#include "../host/folder-host.h"
#include "../src/machine.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

namespace
{
	class runner_host;

	// What omf_lib_map needs while LIB runs: the host whose root it may
	// reach, and the DOS directory LIB was started in.
	const runner_host* lib_host = nullptr;
	std::string lib_directory;

	int map_lib_name(const char* name, char* host_path, int size);

	// The folder host, with the host's terminal as the DOS console and the
	// tools that cannot run emulated standing in for themselves.
	class runner_host final : public folder_host
	{
	public:
		// The console is the terminal's from just before the program starts.
		void attach(terminal* console) { console_ = console; }

		bool console_write(int handle, const uint8_t* data, int length) override
		{
			// Unbuffered, as the original demu wrote, so a log that merges the
			// two streams keeps them in order.
			fflush(stdout);
			console_->write(handle, data, length);
			return true;
		}

		int console_read(uint8_t* data, int length) override
		{
			if (length <= 0) return 0;
			return console_->read(data, length);
		}

		// A key pressed at the terminal, or bytes still to come from the file
		// or pipe standard input was redirected from.
		bool console_ready() override { return console_->ready(); }

		bool console_is_device(int handle) override { return console_->is_device(handle); }

		// A fixed date, so that a build comes out the same whenever it is run,
		// and the real time of day, which CL folds into the names of its
		// temporary files.
		void clock(int& year, int& month, int& day, int& weekday, int& hour, int& minute, int& second,
		           int& hundredths) override
		{
			folder_host::clock(year, month, day, weekday, hour, minute, second, hundredths);
			year = 1988;
			month = 6;
			day = 15;
			weekday = 3;
		}

		// LIB.EXE is an OS/2 bound executable; the library manager in
		// lib-omf.c does its work, on the files LIB's names reach from the
		// DOS directory the program was in.
		int run_native(const char* name, const char* tail, const char* directory) override
		{
			if (std::strcmp(name, "LIB") != 0) return -1;
			lib_host = this;
			lib_directory = directory;
			omf_lib_map = map_lib_name;
			omf_lib_verbose = verbose() ? 1 : 0;
			const int code = omf_lib(tail);
			omf_lib_map = nullptr;
			lib_host = nullptr;
			fflush(stdout);
			fflush(stderr);
			return code;
		}

		void trace(const char* text) override
		{
			if (verbose()) fprintf(stderr, "[demu] %s\n", text);
		}

	private:
		terminal* console_ = nullptr;
	};

	// A name as DOS takes it - on drive C:, from the root with a leading
	// backslash and from LIB's directory without - then the host's file
	// under the root. A name for another drive, or one that climbs out of
	// the root, is refused.
	int map_lib_name(const char* name, char* host_path, int size)
	{
		const char* rest = name;
		if (rest[0] != 0 && rest[1] == ':')
		{
			if (std::toupper(static_cast<unsigned char>(rest[0])) != 'C') return 0;
			rest += 2;
		}
		std::string dos;
		if (rest[0] == '\\' || rest[0] == '/') dos = std::string("C:") + rest;
		else if (!lib_directory.empty() && lib_directory.back() == '\\') dos = lib_directory + rest;
		else dos = lib_directory + "\\" + rest;
		return lib_host != nullptr && lib_host->to_host_path(dos.c_str(), host_path, size) ? 1 : 0;
	}

	// How the host separates the names in a path.
#ifdef _WIN32
	constexpr char host_separator = '\\';
#else
	constexpr char host_separator = '/';
#endif

	// A path in the form a comparison can rely on: full, and with any 8.3
	// short names (C:\PROGRA~1) expanded - or on Linux, with its links
	// followed.
	std::string long_path(const char* path)
	{
#ifdef _WIN32
		char full[MAX_PATH] = {};
		if (GetFullPathNameA(path, MAX_PATH, full, nullptr) == 0) return path;
		char expanded[MAX_PATH] = {};
		const DWORD length = GetLongPathNameA(full, expanded, MAX_PATH);
		return length > 0 && length < MAX_PATH ? expanded : full;
#else
		std::error_code error;
		std::filesystem::path full = std::filesystem::absolute(path, error);
		if (!error) full = std::filesystem::weakly_canonical(full, error);
		return error ? std::string(path) : full.string();
#endif
	}

	// Whether a host path starts with another, compared as the host compares
	// names: without regard to case on Windows.
	bool starts_with(const std::string& text, const std::string& start)
	{
#ifdef _WIN32
		return _strnicmp(text.c_str(), start.c_str(), start.size()) == 0;
#else
		return text.compare(0, start.size(), start) == 0;
#endif
	}

	// A host path under the root, as the DOS path a program sees it by.
	bool dos_path_of(const std::string& root, const char* host_path, std::string& out)
	{
		const std::string full = long_path(host_path);
		if (!starts_with(full, root)) return false;
		const char* rest = full.c_str() + root.size();
		// C:\SRC2 is not under C:\SRC.
		if (root.back() != host_separator && *rest != 0 && *rest != host_separator) return false;
		while (*rest == host_separator) ++rest;
		out = "C:\\";
		for (; *rest != 0; ++rest)
			out += *rest == host_separator ? '\\' : char(std::toupper(static_cast<unsigned char>(*rest)));
		return true;
	}

	// Whether every component of a path is a name DOS can use: eight
	// characters, an optional extension of three, and no spaces.
	bool dos_can_name(const std::string& path)
	{
		size_t start = 3; // past "C:\"
		while (start < path.size())
		{
			size_t end = path.find('\\', start);
			if (end == std::string::npos) end = path.size();
			const std::string part = path.substr(start, end - start);
			const size_t dot = part.find('.');
			const size_t base = dot == std::string::npos ? part.size() : dot;
			const size_t extension = dot == std::string::npos ? 0 : part.size() - dot - 1;
			if (base == 0 || base > 8 || extension > 3 || part.find(' ') != std::string::npos ||
			    (dot != std::string::npos && part.find('.', dot + 1) != std::string::npos))
				return false;
			start = end + 1;
		}
		return true;
	}

	// Whether an entry of a variable is a path on the host, from its root.
	bool host_absolute(const std::string& entry)
	{
#ifdef _WIN32
		return entry.size() >= 3 && std::isalpha(static_cast<unsigned char>(entry[0])) && entry[1] == ':' &&
		       (entry[2] == '\\' || entry[2] == '/');
#else
		return !entry.empty() && entry[0] == '/';
#endif
	}

	// What separates the entries of a list in a variable: ';' on Windows, and
	// ':' on Linux - unless the value is written DOS's way, C:\INC;C:\LIB,
	// when it is DOS's own.
	char list_separator(const char* value)
	{
#ifdef _WIN32
		(void)value;
		return ';';
#else
		return std::strpbrk(value, ";\\") != nullptr ? ';' : ':';
#endif
	}

	// A variable's value with its host paths moved onto drive C:. A list is
	// done entry by entry, and an entry outside the root, or one no DOS
	// program could use, is left out.
	std::string translate(const std::string& root, const char* value)
	{
		const char separator = list_separator(value);
		std::string out;
		for (const char* p = value;;)
		{
			const char* end = std::strchr(p, separator);
			const std::string entry(p, end != nullptr ? size_t(end - p) : std::strlen(p));
			std::string mapped = entry;
			if (host_absolute(entry) && (!dos_path_of(root, entry.c_str(), mapped) || !dos_can_name(mapped)))
				mapped.clear();
			if (!mapped.empty())
			{
				if (!out.empty()) out += ';';
				out += mapped;
			}
			if (end == nullptr) break;
			p = end + 1;
		}
		return out;
	}

	// The command tail, as the original demu built it: each argument after a
	// space, quoted if it has one in it.
	std::string command_tail(int argc, char** argv)
	{
		std::string tail;
		for (int i = 0; i < argc; ++i)
		{
			tail += ' ';
			const bool quote = std::strchr(argv[i], ' ') != nullptr;
			if (quote) tail += '"';
			for (const char* p = argv[i]; *p != 0; ++p)
			{
				if (*p == '"') tail += '\\';
				tail += *p;
			}
			if (quote) tail += '"';
		}
		return tail;
	}

	bool read_whole_file(const char* path, std::vector<uint8_t>& data)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file) return false;
		data.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		return !data.empty();
	}

	bool exists(const std::string& path)
	{
		std::error_code error;
		return std::filesystem::exists(path, error) && !std::filesystem::is_directory(path, error);
	}

	// The value of one of the host's environment variables.
	bool host_variable(const std::string& name, std::string& value)
	{
#ifdef _WIN32
		char text[4096] = {};
		if (GetEnvironmentVariableA(name.c_str(), text, sizeof(text)) == 0) return false;
		value = text;
#else
		const char* text = std::getenv(name.c_str());
		if (text == nullptr) return false;
		value = text;
#endif
		return true;
	}
}

void runner_usage()
{
	printf("Running a program:\n"
	       "  demu [options] <program> [arguments]\n"
	       "      runs a DOS program to its end with its console on this one, and\n"
	       "      returns its exit code\n\n"
	       "  -r <dir>        the host directory that is drive C: (default: the root of\n"
	       "                  the current drive); nothing outside it can be reached\n"
	       "  -e <name>[=<v>] pass one more environment variable; PATH, INCLUDE, LIB,\n"
	       "                  INIT, TMP, TEMP and COUNTRY are passed already\n"
	       "  -cpu <model>    8086-strict (default), 8086, 186 or 386\n"
	       "  -shell          report DOS 4.00 rather than 3.20, for COMMAND.COM\n"
	       "  -v              report DOS calls and file opens on stderr\n"
	       "  -d              describe the executable and exit\n");
}

int run_dos_program(int argc, char** argv)
{
	bool verbose = false;
	bool dump = false;
	bool shell = false;
	cpu_model model = cpu_model::i8086_strict;
	std::string root;
	std::vector<std::string> extra;

	int i = 0;
	for (; i < argc && argv[i][0] == '-'; ++i)
	{
		const char* option = argv[i];
		if (std::strcmp(option, "--") == 0)
		{
			++i;
			break;
		}
		if (std::strcmp(option, "-v") == 0) verbose = true;
		else if (std::strcmp(option, "-d") == 0) dump = true;
		else if (std::strcmp(option, "-shell") == 0) shell = true;
		else if (std::strcmp(option, "-r") == 0 && i + 1 < argc) root = argv[++i];
		else if (std::strcmp(option, "-e") == 0 && i + 1 < argc) extra.push_back(argv[++i]);
		else if (std::strcmp(option, "-cpu") == 0 && i + 1 < argc)
		{
			const char* name = argv[++i];
			if (std::strcmp(name, "8086-strict") == 0) model = cpu_model::i8086_strict;
			else if (std::strcmp(name, "8086") == 0 || std::strcmp(name, "8088") == 0) model = cpu_model::i8086;
			else if (std::strcmp(name, "186") == 0) model = cpu_model::i80186;
			else if (std::strcmp(name, "386") == 0) model = cpu_model::i386;
			else
			{
				fprintf(stderr, "demu: unknown processor %s\n", name);
				return 1;
			}
		}
		else
		{
			fprintf(stderr, "demu: unknown option %s\n\n", option);
			runner_usage();
			return 1;
		}
	}
	if (i >= argc)
	{
		runner_usage();
		return 1;
	}

	// The program, with .COM and then .EXE tried if it was named without one -
	// in either case, where the host's names have case.
	std::string program = argv[i++];
	const size_t separator = program.find_last_of("\\/");
	if (program.find('.', separator == std::string::npos ? 0 : separator) == std::string::npos)
	{
		std::string named = program + ".EXE";
		for (const char* extension : {".COM", ".com", ".EXE", ".exe"})
		{
			if (!exists(program + extension)) continue;
			named = program + extension;
			break;
		}
		program = named;
	}
	if (dump) return show_info(program.c_str());

	std::error_code error;
	const std::filesystem::path current = std::filesystem::current_path(error);
	const std::string cwd = current.string();
	if (root.empty()) root = current.root_path().string(); // "C:\", or "/"

	runner_host host;
	if (!host.set_root(root.c_str()))
	{
		fprintf(stderr, "demu: cannot use %s as drive C:\n", root.c_str());
		return 1;
	}
	root = long_path(host.root());
	host.set_verbose(verbose);
	terminal console;
	host.attach(&console);

	std::string dos_program;
	std::string dos_cwd;
	if (!dos_path_of(root, program.c_str(), dos_program) || !dos_path_of(root, cwd.c_str(), dos_cwd))
	{
		fprintf(stderr, "demu: %s and the current directory have to be inside %s\n", program.c_str(), root.c_str());
		return 1;
	}

	const std::string tail = command_tail(argc - i, argv + i);

	// LIB stands in for itself here too, so that "demu LIB.EXE ..." works.
	char base[16] = {};
	const char* file = dos_program.c_str() + dos_program.rfind('\\') + 1;
	for (int n = 0; file[n] != 0 && file[n] != '.' && n < 15; ++n) base[n] = file[n];
	const int native = host.run_native(base, tail.c_str(), dos_cwd.c_str());
	if (native >= 0) return native;

	std::vector<uint8_t> image;
	if (!read_whole_file(program.c_str(), image))
	{
		fprintf(stderr, "demu: cannot read %s\n", program.c_str());
		return 1;
	}

	// The environment a build tool reads, in the order the original demu
	// gave it, with every host path moved onto drive C:.
	std::vector<std::string> variables = {"COMSPEC=C:\\COMMAND.COM"};
	const auto add = [&](const std::string& assignment)
	{
		const size_t equals = assignment.find('=');
		std::string variable = assignment.substr(0, equals);
		for (char& ch : variable) ch = char(std::toupper(static_cast<unsigned char>(ch)));
		std::string value;
		if (equals != std::string::npos) value = assignment.substr(equals + 1);
		else if (!host_variable(variable, value)) return;
		value = translate(root, value.c_str());
		if (!value.empty()) variables.push_back(variable + "=" + value);
	};
	for (const char* variable : {"PATH", "INCLUDE", "LIB", "INIT", "TMP", "TEMP", "COUNTRY"}) add(variable);
	for (const std::string& assignment : extra) add(assignment);
	std::vector<const char*> strings;
	strings.reserve(variables.size());
	for (const std::string& variable : variables) strings.push_back(variable.c_str());

	machine m;
	m.set_host(&host);
	m.set_cpu_model(model);
	m.set_dos_version(shell ? 4 : 3, shell ? 0 : 20);
	if (!m.set_environment(strings.data(), int(strings.size())))
	{
		fprintf(stderr, "demu: the environment is too big\n");
		return 1;
	}
	if (!m.set_current_directory(dos_cwd.c_str()))
	{
		fprintf(stderr, "demu: cannot make %s the current directory%s\n", dos_cwd.c_str(),
		        dos_cwd.size() >= 66 ? ", longer than DOS allows: give -r a folder nearer to it" : "");
		return 1;
	}
	if (!m.load_program(image.data(), uint32_t(image.size()), dos_program.c_str(), tail.c_str()))
	{
		fprintf(stderr, "demu: %s: %s\n", program.c_str(), m.error());
		return 1;
	}
	m.set_render_enabled(false);
	m.state().trace = verbose;

	while (!m.exited()) m.exec(50000000);

	fflush(stdout);
	if (m.faulted())
	{
		fprintf(stderr, "demu: %s\n", m.error());
		return 1;
	}
	return m.exit_code();
}
