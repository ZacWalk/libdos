/* libdos by Zac Walker
 *
 * Runs libdos's suites: the cases the command line names, or all of them, each with a tally of its own (dd_test.h).
 * --data names the folder of the DOS programs ddc built from tests/dos. */

#include "suites.h"

int main(int argc, char** argv)
{
	static const dd_test_suite* const suites[] = {
		&dos_base_suite,  &dos_cpu_suite,  &dos_video_suite, &dos_dos_suite,      &dos_shell_suite, &dos_programs_suite,
		&dos_debug_suite, &dos_boot_suite, &dos_disk_suite,  &dos_instance_suite, &dos_host_suite,
	};
	return dd_test_main(argc, argv, suites, sizeof suites / sizeof suites[0]);
}

/* The crash handlers, which need the system's headers. */
#define DD_TEST_MAIN 1
#include "dd_test.h"
