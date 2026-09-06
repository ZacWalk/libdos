// libdos by Zac Walker
//
// The folder host's calls to a POSIX system: files as descriptors, which any
// number of opens share and which a delete or rename leaves working; the
// attributes, a file's read-only from its write permission and the rest kept
// as Wine and Samba keep them; and local time.

#include "host-os.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace
{
	// The extended attribute Wine and Samba keep a file's Windows attributes
	// in, beginning with text such as 0x22; the same bits as DOS's. A file's
	// read-only is its write permission instead, but a directory's is kept
	// here with the rest: a directory that cannot be written takes no new
	// files, and a read-only one on Windows does.
	constexpr const char* dos_attribute_name = "user.DOSATTRIB";

	uint8_t kept_bits(bool directory)
	{
		return uint8_t(directory ? 0x01 | 0x02 | 0x04 | 0x20 : 0x02 | 0x04 | 0x20);
	}

	int descriptor(host_os::file file)
	{
		return int(file);
	}

	// What a file or directory nobody has set attributes on has: a file is
	// marked for archiving, as Windows marks a new one.
	uint8_t usual_bits(bool directory)
	{
		return directory ? 0 : 0x20;
	}

	bool stored_bits(const char* path, bool directory, uint8_t& bits)
	{
		// Samba follows the text with more of its own.
		char text[256] = {};
#ifdef __APPLE__
		const ssize_t length = getxattr(path, dos_attribute_name, text, sizeof(text) - 1, 0, 0);
#else
		const ssize_t length = getxattr(path, dos_attribute_name, text, sizeof(text) - 1);
#endif
		if (length < 3 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X')) return false;
		bits = uint8_t(std::strtoul(text + 2, nullptr, 16) & kept_bits(directory));
		return true;
	}

	// Writes the attribute, or removes it where the bits are what a file
	// reads as without it.
	bool store_bits(const char* path, bool directory, uint8_t bits)
	{
		bits &= kept_bits(directory);
		if (bits == usual_bits(directory))
		{
#ifdef __APPLE__
			return removexattr(path, dos_attribute_name, 0) == 0 || errno == ENOATTR || errno == ENOTSUP;
#else
			return removexattr(path, dos_attribute_name) == 0 || errno == ENODATA || errno == ENOTSUP;
#endif
		}
		char text[8] = {};
		snprintf(text, sizeof(text), "0x%x", unsigned(bits));
#ifdef __APPLE__
		return setxattr(path, dos_attribute_name, text, std::strlen(text), 0, 0) == 0;
#else
		return setxattr(path, dos_attribute_name, text, std::strlen(text), 0) == 0;
#endif
	}

	void remove_fd_dos_attribute(int handle)
	{
#ifdef __APPLE__
		fremovexattr(handle, dos_attribute_name, 0);
#else
		fremovexattr(handle, dos_attribute_name);
#endif
	}
}

host_os::file host_os::open(const std::filesystem::path& path, bool read, bool write)
{
	const int access = read && write ? O_RDWR : (write ? O_WRONLY : O_RDONLY);
	const int handle = ::open(path.c_str(), access | O_CLOEXEC);
	if (handle < 0) return no_file;
	// A directory opens on Linux; DOS does not open one as a file.
	struct stat status = {};
	if (fstat(handle, &status) != 0 || S_ISDIR(status.st_mode))
	{
		::close(handle);
		return no_file;
	}
	return handle;
}

host_os::file host_os::create(const std::filesystem::path& path, uint8_t attributes)
{
	const int handle = ::open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
	if (handle < 0) return no_file;
	// A file made again starts with no attributes, as Windows makes one.
	remove_fd_dos_attribute(handle);
	if ((attributes & 0x06) != 0) store_bits(path.c_str(), false, uint8_t((attributes & 0x06) | 0x20));
	if ((attributes & 0x01) != 0)
	{
		struct stat status = {};
		if (fstat(handle, &status) == 0) fchmod(handle, status.st_mode & 07555);
	}
	return handle;
}

void host_os::close(file handle)
{
	::close(descriptor(handle));
}

int host_os::read(file handle, uint8_t* buffer, int length)
{
	ssize_t got = 0;
	do got = ::read(descriptor(handle), buffer, size_t(length));
	while (got < 0 && errno == EINTR);
	return got < 0 ? -1 : int(got);
}

int host_os::write(file handle, const uint8_t* buffer, int length)
{
	ssize_t put = 0;
	do put = ::write(descriptor(handle), buffer, size_t(length));
	while (put < 0 && errno == EINTR);
	return put < 0 ? -1 : int(put);
}

int32_t host_os::seek(file handle, int32_t offset, int origin)
{
	const int whence = origin == 1 ? SEEK_CUR : (origin == 2 ? SEEK_END : SEEK_SET);
	const off_t position = lseek(descriptor(handle), off_t(offset), whence);
	return position < 0 ? -1 : int32_t(position);
}

bool host_os::truncate(file handle)
{
	const off_t position = lseek(descriptor(handle), 0, SEEK_CUR);
	return position >= 0 && ftruncate(descriptor(handle), position) == 0;
}

bool host_os::attributes(const std::filesystem::path& path, uint8_t& result)
{
	struct stat status = {};
	if (stat(path.c_str(), &status) != 0) return false;
	const bool directory = S_ISDIR(status.st_mode);
	uint8_t bits = usual_bits(directory);
	stored_bits(path.c_str(), directory, bits);
	if (!directory && (status.st_mode & 0222) == 0) bits |= 0x01;
	result = bits;
	return true;
}

bool host_os::set_attributes(const std::filesystem::path& path, uint8_t attributes)
{
	struct stat status = {};
	if (stat(path.c_str(), &status) != 0) return false;
	if (S_ISDIR(status.st_mode)) return store_bits(path.c_str(), true, attributes);
	// Changing the attribute takes write permission, which a read-only file
	// has given up; read-only is then taken from everyone, or given back to
	// the owner.
	const bool added_write = (status.st_mode & S_IWUSR) == 0;
	if (added_write && chmod(path.c_str(), (status.st_mode | S_IWUSR) & 07777) != 0) return false;
	bool ok = store_bits(path.c_str(), false, attributes);
	if (!ok)
	{
		if (added_write) chmod(path.c_str(), status.st_mode & 07777);
		return false;
	}
	const mode_t mode = (attributes & 0x01) != 0 ? status.st_mode & ~mode_t(0222) : status.st_mode | S_IWUSR;
	if (chmod(path.c_str(), mode & 07777) != 0) ok = false;
	return ok;
}

void host_os::mark_archive(const std::filesystem::path& path)
{
	uint8_t bits = 0;
	if (stored_bits(path.c_str(), false, bits) && (bits & 0x20) == 0)
		store_bits(path.c_str(), false, uint8_t(bits | 0x20));
}

std::tm host_os::local_time(std::time_t when)
{
	std::tm local = {};
	localtime_r(&when, &local);
	return local;
}
