#pragma once

// libdos by Zac Walker
//
// What the folder host needs from the operating system that the C++ library
// does not give it: files that behave as DOS's do, the attributes beyond the
// directory bit and local time. host-win32.cpp and host-posix.cpp implement
// it; nothing outside src/host/ includes this.

#include <cstdint>
#include <ctime>
#include <filesystem>

namespace host_os
{
	// An open file, as DOS without SHARE has one: a file can be open any
	// number of times, and deleted or renamed while it is.
	using file = intptr_t;
	constexpr file no_file = -1;

	// Opens a file that is there; never a directory.
	file open(const std::filesystem::path& path, bool read, bool write);
	// Makes a file of that name, empty, in place of any that was there, with
	// DOS's read-only/hidden/system/archive bits from `attributes`.
	file create(const std::filesystem::path& path, uint8_t attributes);
	void close(file handle);
	int read(file handle, uint8_t* buffer, int length);
	int write(file handle, const uint8_t* buffer, int length);
	// The position afterwards, or -1. origin is DOS's: 0 the start, 1 here, 2 the end.
	int32_t seek(file handle, int32_t offset, int origin);
	// Ends the file at its position.
	bool truncate(file handle);

	// DOS's attributes other than the directory bit: read-only 01h, hidden
	// 02h, system 04h and archive 20h.
	bool attributes(const std::filesystem::path& path, uint8_t& result);
	bool set_attributes(const std::filesystem::path& path, uint8_t attributes);
	// A file written through the host is to be archived again, which Windows'
	// file systems note for themselves.
	void mark_archive(const std::filesystem::path& path);

	std::tm local_time(std::time_t when);
}
