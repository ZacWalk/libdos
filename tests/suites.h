/* libdos by Zac Walker
 *
 * The suites libdos_tests runs, each defined in its own file. */

#ifndef DOS_TEST_SUITES_H
#define DOS_TEST_SUITES_H

#include "dd_test.h"

extern const dd_test_suite dos_base_suite;
extern const dd_test_suite dos_cpu_suite;
extern const dd_test_suite dos_video_suite;
extern const dd_test_suite dos_dos_suite;
extern const dd_test_suite dos_shell_suite;
extern const dd_test_suite dos_programs_suite;
extern const dd_test_suite dos_debug_suite;
extern const dd_test_suite dos_boot_suite;
extern const dd_test_suite dos_disk_suite;
extern const dd_test_suite dos_instance_suite;
extern const dd_test_suite dos_host_suite;

#endif
