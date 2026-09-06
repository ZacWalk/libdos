// libdos by Zac Walker
//
// The folder host: one directory is the emulated drive, and a program cannot
// see or reach anything outside it. DOS knows each entry by a name of eight
// characters and three, in upper case: its own, or for a longer one an alias
// as Windows makes them (LONGFI~1.TEX). A name is found whatever case the host
// spells it in, by its alias or by its long name, and a directory is listed in
// the order Windows lists one. Standard C++ but for host-os.h.

#include "folder-host.h"

#include "host-os.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace
{
	constexpr int max_files = 64;

	// What FindFirstFile makes of a DOS pattern's wildcards: a * before a dot,
	// every ?, and a dot before a wildcard or at the end.
	constexpr char dos_star = '<';
	constexpr char dos_qm = '>';
	constexpr char dos_dot = '"';

	char upper(char c)
	{
		return c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
	}

	std::string upper_case(std::string text)
	{
		for (char& c : text) c = upper(c);
		return text;
	}

	// A name as the host spells it, in UTF-8; empty for one that has no
	// spelling there.
	std::string text_of(const fs::path& name)
	{
		try
		{
			const std::u8string text = name.u8string();
			return {text.begin(), text.end()};
		}
		catch (const std::system_error&)
		{
			return {};
		}
	}

	bool dos_character(char c)
	{
		return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		       (c != 0 && std::strchr("!#$%&'()-@^_`{}~", c) != nullptr);
	}

	// Whether an upper-case name is one DOS uses as it is: one to eight
	// characters, then a dot and one to three more, or nothing.
	bool is_dos_name(const std::string& name)
	{
		const size_t dot = name.find('.');
		const size_t base = dot == std::string::npos ? name.size() : dot;
		const size_t extension = dot == std::string::npos ? 0 : name.size() - dot - 1;
		if (base == 0 || base > 8 || extension > 3 || (dot != std::string::npos && extension == 0)) return false;
		for (size_t i = 0; i < name.size(); ++i)
			if (i != dot && !dos_character(name[i])) return false;
		return true;
	}

	// What DOS can keep of part of a long name: no spaces or dots, and _ for
	// a character it cannot use - one for a character of several bytes.
	std::string dos_characters(const std::string& text)
	{
		std::string kept;
		for (const char c : text)
		{
			if (c == ' ' || c == '.' || (static_cast<unsigned char>(c) & 0xc0) == 0x80) continue;
			kept += dos_character(c) ? c : '_';
		}
		return kept;
	}

	// The alias Windows makes for a long name: the first six characters DOS
	// can use, ~ and a number, and the first three of the extension - fewer of
	// the name once the number has more digits.
	std::string alias_for(const std::string& upper_name, int number)
	{
		const size_t first = upper_name.find_first_not_of(". ");
		const std::string name = first == std::string::npos ? std::string() : upper_name.substr(first);
		const size_t dot = name.rfind('.');
		std::string base = dos_characters(name.substr(0, dot));
		const std::string extension = dot == std::string::npos ? std::string()
		                                                       : dos_characters(name.substr(dot + 1)).substr(0, 3);
		if (base.empty()) base = "_";
		const std::string tail = "~" + std::to_string(number);
		std::string alias = base.substr(0, tail.size() < 8 ? 8 - tail.size() : 1) + tail;
		if (!extension.empty()) alias += "." + extension;
		return alias;
	}

	// One entry of a host directory, as DOS sees it.
	struct listed
	{
		fs::path host;     // its name on the host
		std::string upper; // that name in upper case, which a long name is also found by
		std::string dos;   // the 8.3 name DOS knows it by
		bool directory = false;
	};

	// A directory's entries in the order Windows lists them, by the host's name
	// ignoring case, each with its DOS name. A name DOS can use keeps it - the
	// first of several that differ only in case - and the rest are given
	// aliases in turn.
	bool list_directory(const fs::path& directory, std::vector<listed>& entries)
	{
		entries.clear();
		std::error_code error;
		for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error))
		{
			listed entry;
			entry.host = it->path().filename();
			entry.upper = upper_case(text_of(entry.host));
			if (entry.upper.empty()) continue;
			std::error_code type_error;
			entry.directory = it->is_directory(type_error);
			entries.push_back(std::move(entry));
		}
		if (error)
		{
			entries.clear();
			return false;
		}

		std::ranges::sort(entries, [](const listed& a, const listed& b)
		{ return a.upper != b.upper ? a.upper < b.upper : a.host.native() < b.host.native(); });

		std::set<std::string> taken;
		for (listed& entry : entries)
			if (is_dos_name(entry.upper) && taken.insert(entry.upper).second) entry.dos = entry.upper;
		std::map<std::string, int> numbered; // the last number given to the aliases a name shares
		for (listed& entry : entries)
		{
			if (!entry.dos.empty()) continue;
			int& number = numbered[alias_for(entry.upper, 1)];
			do entry.dos = alias_for(entry.upper, ++number);
			while (!taken.insert(entry.dos).second);
		}
		return true;
	}

	// A DOS path's components below the root, read as Windows reads one: "."
	// stays where it is, ".." goes up, and a path that would climb out of the
	// root is refused. A name loses any dots and spaces it ends in - "FILE."
	// is FILE - but for the last of a search pattern, where *. means something.
	bool split_path(const char* dos_path, std::vector<std::string>& parts, bool pattern = false)
	{
		parts.clear();
		if (dos_path == nullptr) return false;
		const char* rest = dos_path;
		if (rest[0] != 0 && rest[1] == ':') rest += 2;
		std::string part;
		for (const char* p = rest;; ++p)
		{
			if (*p != 0 && *p != '\\' && *p != '/')
			{
				part += *p;
				continue;
			}
			if (part != "." && part != ".." && !(pattern && *p == 0))
				while (!part.empty() && (part.back() == '.' || part.back() == ' ')) part.pop_back();
			if (part == "..")
			{
				if (parts.empty()) return false;
				parts.pop_back();
			}
			else if (!part.empty() && part != ".") parts.push_back(part);
			part.clear();
			if (*p == 0) return true;
		}
	}

	// Where a DOS path leads on the host, and the name DOS knows its last
	// component by.
	struct located
	{
		fs::path path;
		std::string name;
		bool found = false;
		bool usable = true; // false for a name the host has no spelling for
	};

	// Finds each component as DOS knows it: by its own name whatever the case,
	// by its alias, or by its long name. One that is not there is spelt as it
	// was given, for something about to be made.
	located locate(const fs::path& root, const std::vector<std::string>& parts)
	{
		const std::string root_name = upper_case(text_of(root.filename()));
		located where{root, is_dos_name(root_name) ? root_name : alias_for(root_name, 1), true};
		std::vector<listed> entries;
		try
		{
			for (const std::string& part : parts)
			{
				const std::string wanted = upper_case(part);
				where.name = wanted;
				if (!where.found)
				{
					where.path /= part;
					continue;
				}
				// The usual case costs one look: a name DOS can use, spelt as DOS
				// spells it. A name with a ~ may be an alias Windows made, which
				// need not be the one this host makes.
				std::error_code error;
				if (part == wanted && is_dos_name(wanted) && !wanted.contains('~') &&
				    fs::exists(where.path / part, error))
				{
					where.path /= part;
					continue;
				}
				const listed* match = nullptr;
				if (list_directory(where.path, entries))
				{
					for (const listed& entry : entries)
						if (match == nullptr && entry.dos == wanted) match = &entry;
					for (const listed& entry : entries)
						if (match == nullptr && entry.upper == wanted) match = &entry;
				}
				if (match != nullptr)
				{
					where.path /= match->host;
					where.name = match->dos;
				}
				else
				{
					where.path /= part;
					where.found = false;
				}
			}
		}
		catch (const std::system_error&)
		{
			where.found = false;
			where.usable = false;
		}
		return where;
	}

	// The DOS date and time of a moment, in local time; zero outside the years
	// DOS can hold.
	void dos_times(const fs::file_time_type& time, uint16_t& date, uint16_t& stamp)
	{
		date = 0;
		stamp = 0;
		const auto moment = std::chrono::clock_cast<std::chrono::system_clock>(time);
		const std::tm local = host_os::local_time(std::chrono::system_clock::to_time_t(moment));
		const int year = local.tm_year + 1900;
		if (year < 1980 || year > 2107) return;
		date = uint16_t(((year - 1980) << 9) | ((local.tm_mon + 1) << 5) | local.tm_mday);
		stamp = uint16_t((local.tm_hour << 11) | (local.tm_min << 5) | (local.tm_sec / 2));
	}

	bool describe(const fs::path& path, const std::string& name, host_file_info& info)
	{
		std::error_code error;
		const fs::file_status status = fs::status(path, error);
		if (error || !fs::exists(status)) return false;
		info = host_file_info();
		snprintf(info.name, sizeof(info.name), "%s", name.c_str());
		info.directory = fs::is_directory(status);
		if (!info.directory)
		{
			const uintmax_t size = fs::file_size(path, error);
			info.size = error ? 0 : (size > 0xffffffffu ? 0xffffffffu : uint32_t(size));
		}
		const fs::file_time_type written = fs::last_write_time(path, error);
		if (!error) dos_times(written, info.dos_date, info.dos_time);
		uint8_t attributes = 0;
		if (!host_os::attributes(path, attributes)) attributes = 0;
		info.attributes = uint8_t(attributes | (info.directory ? 0x10 : 0));
		return true;
	}

	// DOS's read-only, which the host's permissions cannot stand for: root
	// writes any file on Linux.
	bool read_only(const fs::path& path)
	{
		uint8_t attributes = 0;
		return host_os::attributes(path, attributes) && (attributes & 0x01) != 0;
	}

	// FindFirstFile's reading of a pattern: *.* is everything, and otherwise ?
	// is one character or none at a dot or the end, *. is a name with no
	// extension, and .* or .? any extension or none.
	std::string translate_pattern(std::string pattern)
	{
		if (pattern == "*.*") return "*";
		for (size_t i = 0; i < pattern.size(); ++i)
		{
			if (i > 0 && pattern[i] == '.' && pattern[i - 1] == '*') pattern[i - 1] = dos_star;
			if (pattern[i] == '?' || pattern[i] == '*')
			{
				if (pattern[i] == '?') pattern[i] = dos_qm;
				if (i > 0 && pattern[i - 1] == '.') pattern[i - 1] = dos_dot;
			}
		}
		if (!pattern.empty() && pattern.back() == '.') pattern.back() = dos_dot;
		// Collapse adjacent wildcards of the same kind to avoid exponential backtracking.
		std::string compact;
		compact.reserve(pattern.size());
		for (const char c : pattern)
		{
			if ((c == '*' || c == dos_star) && !compact.empty() && compact.back() == c) continue;
			compact += c;
		}
		return compact;
	}

	bool pattern_matches(const std::string& pattern, size_t p, const std::string& name, size_t n)
	{
		for (; p < pattern.size(); ++p)
		{
			const char c = pattern[p];
			if (c == '*' || c == dos_star)
			{
				// Any characters; a * from before a dot stops at the name's last.
				const size_t dot = name.rfind('.');
				const size_t limit = c == dos_star && dot != std::string::npos && dot >= n ? dot : name.size();
				for (size_t k = n; k <= limit; ++k)
					if (pattern_matches(pattern, p + 1, name, k)) return true;
				return false;
			}
			if (c == dos_qm)
			{
				if (n < name.size() && name[n] != '.') ++n;
				continue;
			}
			if (c == dos_dot)
			{
				if (n < name.size() && name[n] == '.') ++n;
				else if (n != name.size()) return false;
				continue;
			}
			if (n >= name.size() || name[n] != c) return false;
			++n;
		}
		return n == name.size();
	}

	bool has_wildcards(const std::string& text)
	{
		return text.find_first_of("*?") != std::string::npos;
	}

	// A host path in the narrow encoding the C library opens files by, or
	// nothing for one it cannot spell.
	std::string narrow(const fs::path& path)
	{
		try
		{
			return path.string();
		}
		catch (const std::system_error&)
		{
			return {};
		}
	}
}

struct folder_host::state
{
	struct open_file
	{
		host_os::file handle = host_os::no_file;
		fs::path path;
		bool written = false;
	};

	struct found
	{
		fs::path path;
		std::string name;
	};

	struct search
	{
		bool used = false;
		std::vector<found> matches;
		size_t next = 0;
	};

	fs::path root;
	open_file files[max_files];
	search searches[host_max_searches];

	// A DOS path under the root, or nothing for one that would escape it or
	// that the host cannot spell.
	bool place(const char* dos_path, located& where) const
	{
		std::vector<std::string> parts;
		if (!split_path(dos_path, parts)) return false;
		where = locate(root, parts);
		return where.usable;
	}

	open_file* file(int handle)
	{
		if (handle < 0 || handle >= max_files || files[handle].handle == host_os::no_file) return nullptr;
		return &files[handle];
	}

	int keep(host_os::file handle, const fs::path& path)
	{
		for (int i = 0; i < max_files; ++i)
		{
			if (files[i].handle != host_os::no_file) continue;
			files[i] = open_file{handle, path, false};
			return i;
		}
		host_os::close(handle);
		return -1;
	}
};

folder_host::folder_host() : state_(std::make_unique<state>())
{
	std::error_code error;
	state_->root = fs::current_path(error);
	root_ = narrow(state_->root);
}

folder_host::~folder_host()
{
	for (auto& file : state_->files)
		if (file.handle != host_os::no_file) host_os::close(file.handle);
}

bool folder_host::set_root(const char* directory)
{
	if (directory == nullptr) return false;
	std::error_code error;
	fs::path full;
	try
	{
		full = fs::absolute(fs::path(directory), error).lexically_normal();
	}
	catch (const std::system_error&)
	{
		return false;
	}
	if (error) return false;
	// No trailing separator, but for the root of a file system.
	if (full.has_relative_path() && !full.has_filename()) full = full.parent_path();
	if (!fs::is_directory(full, error)) return false;
	state_->root = full;
	root_ = narrow(full);
	return true;
}

bool folder_host::to_host_path(const char* dos_path, char* out, int out_size) const
{
	if (out == nullptr || out_size <= 0) return false;
	located where;
	if (!state_->place(dos_path, where)) return false;
	const std::string text = narrow(where.path);
	return !text.empty() && snprintf(out, size_t(out_size), "%s", text.c_str()) < out_size;
}

int folder_host::file_open(const char* path, int access)
{
	located where;
	if (!state_->place(path, where) || !where.found) return -1;

	// Some programs ask for write access to files that are read-only; they
	// are opened to read rather than refused, as are files the host will not
	// let be written.
	const bool write = (access == host_open_write || access == host_open_read_write) && !read_only(where.path);
	host_os::file handle = host_os::open(where.path, access != host_open_write || !write, write);
	if (handle == host_os::no_file && write) handle = host_os::open(where.path, true, false);
	if (handle == host_os::no_file) return -1;

	const int kept = state_->keep(handle, where.path);
	if (kept >= 0 && verbose_) report("open", path, kept);
	return kept;
}

int folder_host::file_create(const char* path, uint8_t attributes)
{
	located where;
	if (!state_->place(path, where) || (where.found && read_only(where.path))) return -1;

	const host_os::file handle = host_os::create(where.path, attributes);
	if (handle == host_os::no_file) return -1;

	const int kept = state_->keep(handle, where.path);
	if (kept >= 0 && verbose_) report("create", path, kept);
	return kept;
}

void folder_host::file_close(int handle)
{
	state::open_file* file = state_->file(handle);
	if (file == nullptr) return;
	host_os::close(file->handle);
	*file = state::open_file();
}

int folder_host::file_read(int handle, uint8_t* buffer, int length)
{
	state::open_file* file = state_->file(handle);
	return file != nullptr ? host_os::read(file->handle, buffer, length) : -1;
}

int folder_host::file_write(int handle, const uint8_t* buffer, int length)
{
	state::open_file* file = state_->file(handle);
	if (file == nullptr) return -1;
	const int written = host_os::write(file->handle, buffer, length);
	if (written > 0 && !file->written)
	{
		file->written = true;
		host_os::mark_archive(file->path);
	}
	return written;
}

int32_t folder_host::file_seek(int handle, int32_t offset, int origin)
{
	state::open_file* file = state_->file(handle);
	return file != nullptr ? host_os::seek(file->handle, offset, origin) : -1;
}

bool folder_host::file_truncate(int handle)
{
	state::open_file* file = state_->file(handle);
	return file != nullptr && host_os::truncate(file->handle);
}

// DOS deletes neither a directory nor a read-only file.
bool folder_host::file_delete(const char* path)
{
	located where;
	if (!state_->place(path, where) || !where.found) return false;
	std::error_code error;
	if (!fs::is_regular_file(where.path, error) || read_only(where.path)) return false;
	return fs::remove(where.path, error);
}

// Never over a file that is there.
bool folder_host::file_rename(const char* from, const char* to)
{
	located source;
	located target;
	if (!state_->place(from, source) || !source.found || !state_->place(to, target) || target.found) return false;
	std::error_code error;
	fs::rename(source.path, target.path, error);
	return !error;
}

// As Windows copies a file: its date and its attributes go with it, and the
// copy is marked for archiving. A read-only file is not copied over.
bool folder_host::file_copy(const char* from, const char* to)
{
	located source;
	located target;
	if (!state_->place(from, source) || !source.found || !state_->place(to, target)) return false;
	std::error_code error;
	if (!fs::is_regular_file(source.path, error) || fs::is_directory(target.path, error)) return false;
	if (target.found && read_only(target.path)) return false;
	if (!fs::copy_file(source.path, target.path, fs::copy_options::overwrite_existing, error)) return false;
	const fs::file_time_type written = fs::last_write_time(source.path, error);
	if (!error) fs::last_write_time(target.path, written, error);
	uint8_t attributes = 0;
	if (host_os::attributes(source.path, attributes)) host_os::set_attributes(target.path, uint8_t(attributes | 0x20));
	return true;
}

bool folder_host::file_info(const char* path, host_file_info& info)
{
	located where;
	return state_->place(path, where) && where.found && describe(where.path, where.name, info);
}

bool folder_host::file_set_attributes(const char* path, uint8_t attributes)
{
	located where;
	return state_->place(path, where) && where.found && host_os::set_attributes(where.path, attributes);
}

int folder_host::find_first(const char* pattern, uint8_t attributes, host_file_info& info)
{
	std::vector<std::string> parts;
	if (!split_path(pattern, parts, true) || parts.empty()) return -1;
	const std::string wanted = upper_case(parts.back());
	parts.pop_back();
	const located directory = locate(state_->root, parts);
	std::error_code error;
	if (!directory.found || !fs::is_directory(directory.path, error)) return -1;

	int slot = -1;
	for (int i = 0; i < host_max_searches && slot < 0; ++i)
		if (!state_->searches[i].used) slot = i;
	if (slot < 0) return -1;

	state::search& search = state_->searches[slot];
	search.matches.clear();
	search.next = 0;
	const bool directories = (attributes & 0x10) != 0;
	if (!has_wildcards(wanted) && wanted.back() != '.')
	{
		parts.push_back(wanted);
		const located one = locate(state_->root, parts);
		if (one.found && (directories || !fs::is_directory(one.path, error)))
			search.matches.push_back({one.path, one.name});
	}
	else
	{
		const std::string expression = translate_pattern(wanted);
		// The folder itself and its parent come first, as a folder on Windows
		// lists them - but not the root of a file system, which has neither.
		if (directories && directory.path.has_relative_path())
		{
			if (pattern_matches(expression, 0, ".", 0)) search.matches.push_back({directory.path, "."});
			if (pattern_matches(expression, 0, "..", 0)) search.matches.push_back({directory.path.parent_path(), ".."});
		}
		std::vector<listed> entries;
		list_directory(directory.path, entries);
		for (const listed& entry : entries)
		{
			if (entry.directory && !directories) continue;
			if (pattern_matches(expression, 0, entry.dos, 0) || pattern_matches(expression, 0, entry.upper, 0))
				search.matches.push_back({directory.path / entry.host, entry.dos});
		}
	}
	search.used = true;
	if (!find_next(slot, info)) return -1;
	return slot;
}

bool folder_host::find_next(int search, host_file_info& info)
{
	if (search < 0 || search >= host_max_searches || !state_->searches[search].used) return false;
	state::search& found = state_->searches[search];
	while (found.next < found.matches.size())
	{
		const state::found& match = found.matches[found.next++];
		if (describe(match.path, match.name, info)) return true;
	}
	find_close(search);
	return false;
}

void folder_host::find_close(int search)
{
	if (search < 0 || search >= host_max_searches) return;
	state_->searches[search] = state::search();
}

bool folder_host::make_directory(const char* path)
{
	located where;
	if (!state_->place(path, where) || where.found) return false;
	std::error_code error;
	return fs::create_directory(where.path, error);
}

// Never the root of the drive, nor a read-only directory, which Windows keeps.
bool folder_host::remove_directory(const char* path)
{
	std::vector<std::string> parts;
	if (!split_path(path, parts) || parts.empty()) return false;
	const located where = locate(state_->root, parts);
	std::error_code error;
	return where.found && fs::is_directory(where.path, error) && !read_only(where.path) &&
	       fs::remove(where.path, error);
}

bool folder_host::directory_exists(const char* path)
{
	located where;
	std::error_code error;
	return state_->place(path, where) && where.found && fs::is_directory(where.path, error);
}

uint32_t folder_host::free_space()
{
	std::error_code error;
	const fs::space_info space = fs::space(state_->root, error);
	if (error) return 0x02000000;
	return space.available > 0x7fffffff ? 0x7fffffff : uint32_t(space.available);
}

void folder_host::clock(int& year, int& month, int& day, int& weekday, int& hour, int& minute, int& second,
                        int& hundredths)
{
	const auto now = std::chrono::system_clock::now();
	const std::tm local = host_os::local_time(std::chrono::system_clock::to_time_t(now));
	const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
	year = local.tm_year + 1900;
	month = local.tm_mon + 1;
	day = local.tm_mday;
	weekday = local.tm_wday;
	hour = local.tm_hour;
	minute = local.tm_min;
	second = local.tm_sec;
	hundredths = int(milliseconds % 1000 / 10);
}

void folder_host::trace(const char* text)
{
	if (verbose_) printf("[host] %s\n", text);
}

void folder_host::report(const char* what, const char* path, int handle)
{
	char line[320] = {};
	snprintf(line, sizeof(line), "%s %s -> %d", what, path, handle);
	trace(line);
}
