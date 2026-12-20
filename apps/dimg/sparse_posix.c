/* libdos by Zac Walker
 *
 * See dimg.h. FENCED, as sparse_win.c is: a file a POSIX system lengthens is sparse already, so there is nothing to ask
 * for. CMake builds this everywhere but Windows. */

#include "dimg.h"

void dimg_make_sparse(const sys_file* file)
{
	(void)file;
}
