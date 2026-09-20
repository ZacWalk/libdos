/* libdos by Zac Walker
 *
 * dimg: what its entry shares with the files that reach the system for it. */

#ifndef DIMG_H
#define DIMG_H

#include "libdesktop/sys/file.h"

/* Asks the system to keep an image file sparse, so that the sectors never written take no space: Windows is asked
   (sparse_win.c), and a file a POSIX system lengthens is sparse already (sparse_posix.c). A file system that cannot
   keep one sparse has the image written whole, so whether it could is not said. */
void dimg_make_sparse(const sys_file* file);

#endif
