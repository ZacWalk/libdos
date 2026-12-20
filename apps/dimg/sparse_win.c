/* libdos by Zac Walker
 *
 * See dimg.h. FENCED: the Windows call that marks a file sparse; CMake builds this on Windows and sparse_posix.c
 * elsewhere. */

#include "dimg.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>

void dimg_make_sparse(const sys_file* file)
{
	DWORD returned = 0;
	/* A file system that cannot keep the file sparse writes it whole, which is all that changes. */
	(void)DeviceIoControl((HANDLE)file->native, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &returned, NULL);
}
