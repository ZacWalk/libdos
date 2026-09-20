/* libdos by Zac Walker
 *
 * Runs the folder host's suites, which reach the host's own folders through libdesktop's sys layer: the cases the
 * command line names, or all of them, each with a tally of its own (dd_test.h). --data names the folder of the DOS
 * programs ddc built. */

#include "folder_suites.h"

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {&dos_header_suite, &dos_folder_suite, &dos_xtree_suite};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
