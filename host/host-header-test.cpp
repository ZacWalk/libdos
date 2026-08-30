// Purpose: Verify that using the host interface does not pull the headers of the operating system into dui.
#include "folder-host.h"

// windows.h, and the POSIX headers host-posix.cpp uses that the C++ library does not include itself.
#if defined(_WINDOWS_) || defined(_FCNTL_H) || defined(_SYS_STAT_H) || defined(_SYS_XATTR_H)
#error The host header must not include the headers of the operating system.
#endif

#include <type_traits>

static_assert(std::is_base_of_v<host_services, folder_host>);
static_assert(!std::is_copy_constructible_v<folder_host>);

int main()
{
	return 0;
}
