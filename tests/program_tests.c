/* libdos by Zac Walker
 *
 * C programs ddc compiled for DOS at build time, from tests/dos, each for the 8086 and for the 386, run on the
 * processor they were compiled for - the 8086's code on the strict 8086, which stops at anything an 8088 does not
 * have: expressions and control flow, 32-bit arithmetic through helpers, the code generator's special cases, calls at
 * each optimisation level, function pointers and goto, variadic arguments, EXEC, constants, structure copies and
 * zeroed storage, exit codes, files, a small-model .EXE, and the C library in dos/lib against the headers in
 * dos/include. */

#include "fake_host.h"
#include "suites.h"
#include "support.h"

#include <stdio.h>
#include <string.h>

static const dos_test_cpu cpus[] = {DOS_TEST_8086, DOS_TEST_386};

static dos_test_outcome run_program(dd_test* t, const char* name, dos_test_cpu cpu, const dos_host* host)
{
	return dos_test_run(t, dos_test_program_for(t, name, cpu), dos_test_model(cpu), host);
}

/* Expressions, control flow, recursion, pointers and the preprocessor. */
static void test_arithmetic(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dos_test_outcome out = run_program(t, "arithmetic", cpus[i], NULL);
		if (!DD_EXPECT(t, out.loaded && out.exited))
		{
			continue;
		}
		DD_EXPECT(t, dos_test_contains(out.screen, "A55"));  /* recursion and unsigned printing */
		DD_EXPECT(t, dos_test_contains(out.screen, "B137")); /* operator precedence */
		DD_EXPECT(t, dos_test_contains(out.screen, "C42"));  /* structure members */
		DD_EXPECT(t, dos_test_contains(out.screen, "D100")); /* arrays and pointer parameters */
		DD_EXPECT(t, dos_test_contains(out.screen, "E2"));   /* switch picks the right case */
		DD_EXPECT(t, dos_test_contains(out.screen, "F"));    /* the preprocessor defines __DOS__ */
	}
}

/* 32-bit arithmetic, which an 8086 has no instruction for: everything harder than an add goes through a helper the
   compiler emits. */
static void test_wide(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dos_test_outcome out = run_program(t, "wide", cpus[i], NULL);
		if (!DD_EXPECT(t, out.loaded && out.exited))
		{
			continue;
		}
		DD_EXPECT(t, dos_test_contains(out.screen, "A700000"));  /* a 32-bit multiply */
		DD_EXPECT(t, dos_test_contains(out.screen, "B14285"));   /* a signed 32-bit divide */
		DD_EXPECT(t, dos_test_contains(out.screen, "C5"));       /* a 32-bit remainder */
		DD_EXPECT(t, dos_test_contains(out.screen, "D-14285"));  /* a negative divide truncates towards zero */
		DD_EXPECT(t, dos_test_contains(out.screen, "E1048576")); /* a 32-bit shift */
		DD_EXPECT(t, dos_test_contains(out.screen, "F1"));       /* a 32-bit comparison */
		DD_EXPECT(t, dos_test_contains(out.screen, "G4000000")); /* an unsigned 32-bit divide */
		DD_EXPECT(t, dos_test_contains(out.screen, "H5000000")); /* a 32-bit global accumulates */
		DD_EXPECT(t, dos_test_contains(out.screen, "I4"));       /* long is four bytes */
	}
}

/* The shapes the code generator has special cases for: an operand placed rather than pushed, a comparison left in the
   flags, a dereference whose address stays in memory, a statement applied straight to a variable, and a loop with its
   condition at the bottom. */
static void test_placement(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dos_test_outcome out = run_program(t, "placement", cpus[i], NULL);
		DD_EXPECT(t, out.loaded && dos_test_contains(out.screen, "OK"));
	}
}

/* Calls, small and large, mean the same whatever the optimiser made of them: the same answers unoptimised, at -O2 and
   at -O3. */
static void test_calls(dd_test* t)
{
	static const char* const levels[] = {"calls-O0", "calls-O2", "calls-O3"};
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		for (size_t level = 0; level < sizeof levels / sizeof levels[0]; ++level)
		{
			const dos_test_outcome out = run_program(t, levels[level], cpus[i], NULL);
			DD_EXPECT(t, out.loaded && dos_test_contains(out.screen, "OK"));
		}
	}
}

/* Function pointers, which reach a callee through a frame slot rather than a relative call, and goto. */
static void test_indirect(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dos_test_outcome out = run_program(t, "indirect", cpus[i], NULL);
		if (!DD_EXPECT(t, out.loaded && out.exited))
		{
			continue;
		}
		DD_EXPECT(t, dos_test_contains(out.screen, "A42"));  /* a call through a pointer variable */
		DD_EXPECT(t, dos_test_contains(out.screen, "B49"));  /* (*f)(x) and f(x) mean the same */
		DD_EXPECT(t, dos_test_contains(out.screen, "C200")); /* a function passed as an argument */
		DD_EXPECT(t, dos_test_contains(out.screen, "D35"));  /* a call through an array element */
		DD_EXPECT(t, dos_test_contains(out.screen, "E22"));  /* a call through a structure member */
		DD_EXPECT(t, dos_test_contains(out.screen, "F36"));  /* a global initialised with a function */
		DD_EXPECT(t, dos_test_contains(out.screen, "G4"));   /* goto jumps to a label */
	}
}

/* Variadic arguments, found by address above the last named parameter rather than passed in any declared slot. */
static void test_variadic(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dos_test_outcome out = run_program(t, "variadic", cpus[i], NULL);
		if (!DD_EXPECT(t, out.loaded && out.exited))
		{
			continue;
		}
		DD_EXPECT(t, dos_test_contains(out.screen, "A100"));     /* summed in order */
		DD_EXPECT(t, dos_test_contains(out.screen, "B7"));       /* a single variadic argument */
		DD_EXPECT(t, dos_test_contains(out.screen, "C700000z")); /* a 32-bit one takes two slots */
	}
}

/* Loading a child through INT 21h AH=4Bh and coming back. */
static void test_exec(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dd_view_u8 child = dos_test_program_for(t, "child", cpus[i]);
		dos_fake_host* host = dos_fake_host_create(t);
		if (child.len != 0 && host != NULL)
		{
			DD_EXPECT(t, dos_fake_host_add_file(host, "C:\\KID.COM", child));
			const dos_host table = dos_fake_host_table(host);
			const dos_test_outcome out = run_program(t, "parent", cpus[i], &table);
			DD_EXPECT(t, out.loaded && dos_test_contains(out.screen, "PXQ"));
		}
		dos_fake_host_destroy(host);
	}
}

/* The type of a constant decides how much of it travels: a decimal literal with a U suffix that fits in 16 bits is an
   unsigned int, a cast narrows a constant as the register would hold it, and a floating constant converted to an
   integer is folded where it is written. */
static void test_constants(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dos_test_outcome out = run_program(t, "constants", cpus[i], NULL);
		DD_EXPECT(t, out.loaded && dos_test_contains(out.screen, "[YYYYYYY]"));
	}
}

/* A structure assigned whole, which the generated code copies as a block, and storage that starts zeroed, which the
   startup clears. */
static void test_copies(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dos_test_outcome out = run_program(t, "copies", cpus[i], NULL);
		DD_EXPECT(t, out.loaded && out.exited && dos_test_contains(out.screen, "S"));
		DD_EXPECT_EQ_U64(t, 5, out.exit_code);
	}
}

/* What main returns is the exit code: loops, a switch, structures, a local array, a string and recursion add up to
   252. */
static void test_exits(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		const dos_test_outcome out = run_program(t, "exits", cpus[i], NULL);
		DD_EXPECT(t, out.loaded && out.exited);
		DD_EXPECT_EQ_U64(t, 252, out.exit_code);
	}
}

/* Files on the host's drive, made, written, read back, deleted and gone; calls through a table of pointers; and a
   program that ends with AH=4Ch from below main. The folder host's suite runs it on a real folder. */
static void test_files(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		dos_fake_host* host = dos_fake_host_create(t);
		if (host != NULL)
		{
			const dos_host table = dos_fake_host_table(host);
			const dos_test_outcome out = run_program(t, "files", cpus[i], &table);
			DD_EXPECT(t, out.loaded && out.exited);
			DD_EXPECT_EQ_U64(t, 42, out.exit_code);
			DD_EXPECT(t, !dos_fake_host_has_file(host, "C:\\ROUND.TXT"));
		}
		dos_fake_host_destroy(host);
	}
}

/* A small-model MZ .EXE: separate code and data segments with 50 KiB of zeroed storage. */
static void test_small_exe(dd_test* t)
{
	for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
	{
		char name[64];
		(void)snprintf(name, sizeof name, "small-%s.exe", dos_test_cpu_name(cpus[i]));
		const dd_view_u8 image = dos_test_program(t, name);
		DD_EXPECT(t, image.len >= 32 && image.p[0] == 'M' && image.p[1] == 'Z');
		const dos_test_outcome out = dos_test_run(t, image, dos_test_model(cpus[i]), NULL);
		DD_EXPECT(t, out.loaded && out.exited);
		DD_EXPECT_EQ_U64(t, 42, out.exit_code);
	}
}

/* The C library, dos/lib/libc.c, against the headers in dos/include: compiled as a source of its own (clib) and
 * included into the program (clib1). The program writes a file on the host's drive. */
static void test_clib(dd_test* t)
{
	static const char* const names[] = {"clib", "clib1"};
	for (size_t n = 0; n < sizeof names / sizeof names[0]; ++n)
	{
		for (size_t i = 0; i < sizeof cpus / sizeof cpus[0]; ++i)
		{
			dos_fake_host* host = dos_fake_host_create(t);
			if (host == NULL)
			{
				continue;
			}
			const dos_host table = dos_fake_host_table(host);
			const dos_test_outcome out = run_program(t, names[n], cpus[i], &table);
			if (DD_EXPECT(t, out.loaded && out.exited))
			{
				DD_EXPECT_EQ_U64(t, 7, out.exit_code);
				DD_EXPECT(t, dos_test_contains(out.screen, "A6 abcdef|"));                  /* strcpy, strcat, strlen */
				DD_EXPECT(t, dos_test_contains(out.screen, "B65535 beef BEEF -70000 z%|")); /* printf's conversions */
				DD_EXPECT(t, dos_test_contains(out.screen, "C9 tru|")); /* snprintf truncates, counts it all */
				DD_EXPECT(t, dos_test_contains(out.screen, "Dttru|"));  /* memmove overlapping */
				DD_EXPECT(t, dos_test_contains(out.screen, "E-42 1|")); /* atoi and strcmp */
				DD_EXPECT(t, dos_test_contains(out.screen, "F1 1|"));   /* malloc, and its heap's end */
				/* LONG_MIN printed and read back, and the largest unsigned long */
				DD_EXPECT(t, dos_test_contains(out.screen, "G-2147483648 -2147483648 4294967295|"));
				DD_EXPECT(t, dos_test_contains(out.screen, "H16838 5758 10113|")); /* rand after srand(1) */
				DD_EXPECT(t, dos_test_contains(out.screen, "I0 3 3|"));   /* fwrite refuses a size that wraps */
				DD_EXPECT(t, dos_test_contains(out.screen, "J0 3 abc|")); /* and so does fread */
				DD_EXPECT(t, dos_test_contains(out.screen, "K42 70000 -32768 -2147483648|"));
				DD_EXPECT(t, dos_fake_host_file_is(host, "C:\\CLIB.TXT", "abc"));
				DD_EXPECT_EQ_U64(t, 0, dos_fake_host_open_files(host));
			}
			dos_fake_host_destroy(host);
		}
	}
}

static const dd_test_case cases[] = {
	{"arithmetic", test_arithmetic},
	{"wide", test_wide},
	{"placement", test_placement},
	{"calls", test_calls},
	{"indirect", test_indirect},
	{"variadic", test_variadic},
	{"exec", test_exec},
	{"constants", test_constants},
	{"copies", test_copies},
	{"exits", test_exits},
	{"files", test_files},
	{"small_exe", test_small_exe},
	{"clib", test_clib},
};

const dd_test_suite dos_programs_suite = {"programs", cases, sizeof cases / sizeof cases[0]};
