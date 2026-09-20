/* libdos by Zac Walker
 *
 * The host header's boundary: including the folder host's header pulls in no operating system's headers, so an
 * application on it stays on the GUI side of the boundary; and its functions have the types it declares. Fenced: the
 * #if below, which names the systems' own header guards, is the check, and nothing is called or linked for it. */

#include "libdos/folder-host.h"

/* windows.h, and the POSIX headers a system call of the host would need. */
#if defined(_WINDOWS_) || defined(_FCNTL_H) || defined(_SYS_STAT_H) || defined(_SYS_XATTR_H) || defined(_UNISTD_H)
#error The host header must not include the headers of the operating system.
#endif

#include "folder_suites.h"

_Static_assert(_Generic(dos_folder_host_table, dos_host (*)(dos_folder_host*): 1, default: 0),
               "dos_folder_host_table has the declared type");
_Static_assert(_Generic(dos_folder_host_create,
                   dd_status (*)(const dos_folder_host_config*, const dd_allocator*, dos_folder_host**, dd_error*): 1,
                   default: 0),
               "dos_folder_host_create has the declared type");
_Static_assert(_Generic(dos_folder_host_set_root, dd_status (*)(dos_folder_host*, dd_string): 1, default: 0),
               "dos_folder_host_set_root has the declared type");

static void test_boundary(dd_test* t)
{
	DD_EXPECT(t, _Generic(dos_folder_host_init,
	              dd_status (*)(dd_slice_u8, const dos_folder_host_config*, dos_folder_host**, dd_error*): true,
	              default: false));
	DD_EXPECT(t, _Generic(dos_folder_host_to_host_path,
	              dd_status (*)(const dos_folder_host*, dd_string, dd_slice_u8, size_t*): true,
	              default: false));
}

static const dd_test_case cases[] = {
	{"boundary", test_boundary},
};

const dd_test_suite dos_header_suite = {"header", cases, sizeof cases / sizeof cases[0]};
