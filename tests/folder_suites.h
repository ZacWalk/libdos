/* libdos by Zac Walker
 *
 * The suites libdos_folder_host_tests runs: the folder host against real folders, XTree driving it from a program,
 * and the host header's boundary. */

#ifndef DOS_TEST_FOLDER_SUITES_H
#define DOS_TEST_FOLDER_SUITES_H

#include "dd_test.h"

extern const dd_test_suite dos_folder_suite;
extern const dd_test_suite dos_xtree_suite;
extern const dd_test_suite dos_header_suite;

#endif
