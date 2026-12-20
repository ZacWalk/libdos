/* libdos by Zac Walker
 *
 * Runs dui's suite (dui_tests.c): the cases the command line names, or all of them, each with a tally of its own
 * (dd_test.h). */

#include "dd_test.h"

extern const dd_test_suite dui_suite;

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {&dui_suite};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
