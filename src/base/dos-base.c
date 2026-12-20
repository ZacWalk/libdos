/* libdos by Zac Walker
 *
 * The base's one function: the trap a broken invariant stops at. */

#include "dos-base.h"

#include <stdio.h>
#include <stdlib.h>

_Noreturn void dos_trap(const char* what, const char* file, int line)
{
	(void)fprintf(stderr, "dos: check failed: %s at %s:%d\n", what, file, line);
	(void)fflush(stderr);
	abort();
}
