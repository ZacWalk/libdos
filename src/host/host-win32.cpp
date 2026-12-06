// libdos by Zac Walker
//
// The folder host's calls to Windows: files opened the way DOS without SHARE
// opens them, the file attributes and local time.

#include "host-os.h"

#include <windows.h>

namespace
{
	// DOS without SHARE lets a file be opened any number of times, and a
	// program may delete or rename one another handle still has open - LINK
	// creates its map file and then opens it again.
	constexpr DWORD share_all = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

	HANDLE handle_of(host_os::file file)
	{
		return reinterpret_cast<HANDLE>(file);
	}

	host_os::file file_of(HANDLE handle)
	{
		return handle == INVALID_HANDLE_VALUE ? host_os::no_file : reinterpret_cast<host_os::file>(handle);
	}
}

host_os::file host_os::open(const std::filesystem::path& path, bool read, bool write)
{
	DWORD desired = 0;
	if (read) desired |= GENERIC_READ;
	if (write) desired |= GENERIC_WRITE;
	return file_of(
		CreateFileW(path.c_str(), desired, share_all, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
}

host_os::file host_os::create(const std::filesystem::path& path, uint8_t attributes)
{
	DWORD flags = 0;
	if (attributes & 0x01) flags |= FILE_ATTRIBUTE_READONLY;
	if (attributes & 0x02) flags |= FILE_ATTRIBUTE_HIDDEN;
	if (attributes & 0x04) flags |= FILE_ATTRIBUTE_SYSTEM;
	return file_of(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, share_all, nullptr, CREATE_ALWAYS,
	                           flags != 0 ? flags : FILE_ATTRIBUTE_NORMAL, nullptr));
}

void host_os::close(file handle)
{
	CloseHandle(handle_of(handle));
}

int host_os::read(file handle, uint8_t* buffer, int length)
{
	DWORD read = 0;
	if (!ReadFile(handle_of(handle), buffer, DWORD(length), &read, nullptr)) return -1;
	return int(read);
}

int host_os::write(file handle, const uint8_t* buffer, int length)
{
	DWORD written = 0;
	if (!WriteFile(handle_of(handle), buffer, DWORD(length), &written, nullptr)) return -1;
	return int(written);
}

int32_t host_os::seek(file handle, int32_t offset, int origin)
{
	const DWORD method = origin == 1 ? FILE_CURRENT : (origin == 2 ? FILE_END : FILE_BEGIN);
	LARGE_INTEGER move = {};
	move.QuadPart = offset;
	LARGE_INTEGER position = {};
	if (!SetFilePointerEx(handle_of(handle), move, &position, method)) return -1;
	if (position.QuadPart < 0 || position.QuadPart > 0x7fffffff) return -1;
	return int32_t(position.QuadPart);
}

bool host_os::truncate(file handle)
{
	return SetEndOfFile(handle_of(handle)) != 0;
}

bool host_os::attributes(const std::filesystem::path& path, uint8_t& result)
{
	const DWORD attributes = GetFileAttributesW(path.c_str());
	if (attributes == INVALID_FILE_ATTRIBUTES) return false;
	result = 0;
	if (attributes & FILE_ATTRIBUTE_READONLY) result |= 0x01;
	if (attributes & FILE_ATTRIBUTE_HIDDEN) result |= 0x02;
	if (attributes & FILE_ATTRIBUTE_SYSTEM) result |= 0x04;
	if (attributes & FILE_ATTRIBUTE_ARCHIVE) result |= 0x20;
	return true;
}

bool host_os::set_attributes(const std::filesystem::path& path, uint8_t attributes)
{
	DWORD flags = 0;
	if (attributes & 0x01) flags |= FILE_ATTRIBUTE_READONLY;
	if (attributes & 0x02) flags |= FILE_ATTRIBUTE_HIDDEN;
	if (attributes & 0x04) flags |= FILE_ATTRIBUTE_SYSTEM;
	if (attributes & 0x20) flags |= FILE_ATTRIBUTE_ARCHIVE;
	return SetFileAttributesW(path.c_str(), flags != 0 ? flags : FILE_ATTRIBUTE_NORMAL) != 0;
}

void host_os::mark_archive(const std::filesystem::path& path)
{
	(void)path;
}

std::tm host_os::local_time(std::time_t when)
{
	std::tm local = {};
	localtime_s(&local, &when);
	return local;
}
