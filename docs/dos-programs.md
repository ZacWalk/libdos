# Building DOS programs

demu compiles C into a DOS `.COM` or small-model MZ `.EXE` with ddc, which it links as a library. ddc's
[DOS target](../../ddc/docs/dos.md) is the authority on the language and the target: the program's layout and startup,
the data model, the calling convention, the builtins and the runtime, and what ddc refuses. This document has what
libdos adds: demu's two commands, the headers and C library in `dos/`, the example programs, and how they are checked.

## Compiling

```powershell
.\exe\demu.exe --cc .\examples\hello\hello.c            # writes .\examples\hello\hello.COM
.\exe\demu.exe --run .\examples\hello\hello.COM --screen
.\exe\demu.exe --cc main.c util.c -o PROG.COM           # two translation units, linked
.\exe\demu.exe --cc prog.c dos\lib\libc.c -I dos\include
.\exe\demu.exe --ccbench .\examples\bench\bench.c       # compile, run, and report the work
```

`demu --cc` compiles each source as a translation unit and links them into one program, named after the first source
with `.COM`, or `.EXE` under `--format exe`, unless `-o` names it. It takes these of ddc's
[options](../../ddc/docs/dos.md), with a space rather than `=` before a long option's value, and refuses any other:

| Option | |
| --- | --- |
| `-o <file>` | The program's name; one ending `.exe` selects `--format exe` unless `--format` is given |
| `-I <dir>` | A directory to look in for an `#include`; `-I<dir>` too |
| `-D <name>[=<value>]` | A macro defined in every source; `-D<name>` too |
| `-O0` to `-O3` | How far ddc optimises; `-O2` unless given |
| `--cpu 8086`, `--cpu 386` | The processor the code is for; the 8086 unless given |
| `--format com`, `--format exe` | A `.COM`, unless given, or an MZ `.EXE` |
| `--stack <bytes>` | The program's stack, from 256 to 61440 bytes |
| `--map` | Each function kept, with its address and size, largest first |

It prints the program's size - `<first source>: <n> bytes (<c> code, <d> data), <z> zeroed above` - and
`Wrote <file>`, after the map when there is one. ddc's diagnostics go to standard error. A program with errors is not
written, and demu exits 1, as it does for an option it does not know.

`demu --ccbench` takes the same options but `-o` and `--map`, and prints the program's size as `--cc` does. Then it
runs the program from memory as `C:\CCBENCH.COM`, or `.EXE`, with nothing drawn, on a drive C: that is an empty folder
of its own in the system's temporary folder, removed afterwards. It gives the program 36000 frames, ten emulated
minutes, to end, and exits 1 if it has not; otherwise it prints the exit code, the instructions and cycles the program
took, the host's time to emulate them, and the first problem the machine reported, if any.
`.\dd.ps1 bench` builds the release and runs it on `examples/bench/bench.c`, or on the source named after it, with the
options that follow.

## Headers and the C library

ddc supplies no headers. `dos/include` holds the standard ones a DOS program includes and three of DOS's own,
`<conio.h>`, `<dos.h>` and `<i86.h>`; `dos/lib/libc.c` defines what `<stdio.h>`, `<stdlib.h>` and `<string.h>`
declare. `libc.c` is a translation unit of its own, compiled with the program's sources as in the example above, or a
program that is one source includes it once (`#include <libc.c>`, with `dos\lib` among its `-I` directories). It is
small on purpose:

- `malloc` takes from a static block of `HEAP_SIZE` bytes, 4096 unless `-D` defines it, and `free` does nothing.
- `printf` handles `%d %i %u %x %X %c %s %%`, with `l`, and skips flags, width and precision.
- `fopen` in append mode moves to the end once, when the file is opened, not before every write.
- `fread` and `fwrite` return zero without transferring anything when the byte count does not fit in DOS's 16-bit
  count. `abs` and `labs` return the input unchanged when its positive magnitude cannot be represented.
- `getenv` always returns a null pointer, and `abort` exits with 3.

The functions the other headers declare - in `<ctype.h>`, `<conio.h>`, `<dos.h>`, `<i86.h>`, `<time.h>`, `<unistd.h>`
and `<signal.h>` - have no definition in libdos: a program that calls one defines it, or ddc reports the name undefined
([linking](../../ddc/docs/dos.md#linking)). `tests/dos/clib.c` is built against the headers and `libc.c` both ways,
for the 8086 and the 386, and the tests check what it prints; the other programs in `tests/dos/` and `examples/` reach
DOS through ddc's [builtins](../../ddc/docs/dos.md#builtins-and-the-runtime).

## The example programs

`examples/hello/hello.c` and `examples/shell/shell.c` use no C library: `examples/shell/dos.h` is the small DOS
interface they share - the console, strings, files, directories and EXEC - compiled into each. `shell.c` is a DOS
command interpreter ([tools.md](tools.md#building-dos-programs)).

`examples/bench/bench.c` is the yardstick for the code ddc makes: the shapes a game's inner loops are made of, with a
checksum it prints and returns as its exit code, so that a change that breaks something shows as a wrong answer rather
than a faster one. `examples/bench/roundtrip.c` takes a file through INT 21h: made, written, read back and deleted.

`examples/xtree/` is an XTree file manager for the IBM PC 5150 - an 8088 with an MDA, CGA, EGA or VGA, under DOS 2.0 or
later - in five translation units with no C library, built as a small-model `.EXE`. On a CGA it writes the screen
during the vertical retrace, so that the picture does not snow.

```powershell
.\dd.ps1 xtree                    # build exe\XTREE.EXE and start it in dui
.\dd.ps1 xtree C:\DOS             # with C:\DOS as drive C:
cd .\examples\xtree
..\..\exe\demu.exe --cc xtree.c dosio.c tree.c screen.c ops.c --stack 3072 -o XTREE.EXE
```

`.\dd.ps1 xtree` builds the release, compiles XTree into `exe\XTREE.EXE` with a 3072-byte stack and any options after
the folder, and runs it in dui with that folder, the current one unless named, as drive C:.

## How demu calls ddc

`apps/demu/cc_ddc.c` is the one file of demu that calls ddc, through its library `ddc::core`
([the library](../../ddc/docs/dos.md#the-library)), in demu's own process. It hands ddc the sources, include
directories and defines as `dd_string`s, demu's allocator, and a loader that reads each file ddc asks for from the
host's disk: a name written DOS's way is found with either slash and, where names have case, whatever the case of each
part. ddc's diagnostics go to standard error, the map and the program are taken from its result, and the result goes
back to ddc to be freed.

## Checking it

At build time ddc's own executable, not demu, compiles the programs in `tests/dos/`, and `examples/xtree/`, into the
build's `dos-programs/` folder, which the suites are given with `--data` ([the suites](building.md#the-suites)). The
`programs` suite runs those built for both processors - for the 8086 on the strict 8086, which stops at anything an
8088 does not have, and for the 386 on the 386 - checking what each prints and returns, with `calls` at -O0, -O2 and
-O3 and `small` as an `.EXE`. Programs built for the 8086 alone check the rest: handles, COMMAND.COM /C, the console's
screen, a child's environment, redirected input and directory searches in the `dos` suite, and INT 13h in the `boot`
suite. The `xtree` suite drives XTree through a session against a real folder on the strict 8086, and starts it on a
monochrome adapter with a folder named on its command line.

The `demu-cli` test checks demu's side: that `--cc` writes a `.COM`, and an MZ `.EXE` for a `.exe` name; that `--map`
leaves out a function nothing reaches; that a program ddc refuses names its file and line and is not written; and that
`--ccbench` refuses `--map` and runs `bench.c` to its end. What ddc refuses for DOS, and why, is ddc's to test.

`tools/ddc-fingerprint.ps1` keeps watch on what ddc makes of libdos's programs. It compiles `bench.c` - for the 8086,
for the 386 and at -O0 - `roundtrip.c`, the shell, `hello.c` and XTree with demu, and records each program's size and
the first 16 hex digits of its SHA-256, and the line `--ccbench` gives for `bench.c`'s exit code, instructions and
cycles, in `tools/ddc-fingerprint.txt`. Without `-Save` it compares, and prints `Unchanged.` and exits 0, or `CHANGED:`
and the difference and exits 1. A difference - a new ddc pin, a sibling checkout's edits, a change to one of the
programs or a header it includes - is not a failure, but it is looked at and recorded again on purpose:

```powershell
.\tools\ddc-fingerprint.ps1 -Release         # compare with the record, using exe\demu rather than demu-d
.\tools\ddc-fingerprint.ps1 -Release -Save   # record what ddc makes afresh
```

## Where this lives

| Subject | Code |
| --- | --- |
| `--cc` and `--ccbench` | `apps/demu/cc.c`: `parse_request`, `compile_command`, `bench_program` |
| The call into ddc and the loader | `apps/demu/cc_ddc.c`: `demu_cc_compile`, `find_file`, `print_map` |
| The headers and the C library | `dos/include/`, `dos/lib/libc.c` |
| The example programs | `examples/hello/`, `examples/shell/`, `examples/bench/`, `examples/xtree/` |
| The programs the tests run | `tests/dos/`, `libdos_dos_program` in `CMakeLists.txt` |
| Running them | `tests/program_tests.c`, `tests/dos_tests.c`, `tests/boot_tests.c`, `tests/xtree_tests.c` |
| demu's own checks | `cmake/demu-test.cmake` |
| The fingerprint | `tools/ddc-fingerprint.ps1`, `tools/ddc-fingerprint.txt` |
| The wrappers' `bench` and `xtree` | `dd.ps1`, `dd` |
