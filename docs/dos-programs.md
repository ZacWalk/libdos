# Building DOS programs

demu compiles C into a DOS `.COM` or small-model MZ `.EXE` with
[ddc](https://github.com/ZacWalk/ddc),
an optimising C compiler it embeds as a library. ddc's
[docs/dos.md](https://github.com/ZacWalk/ddc/blob/main/docs/dos.md) is the
authority on the language and the target: what ddc accepts and refuses for DOS,
the data model, the calling convention, the runtime, and where it differs from
other compilers for DOS. This document covers what libdos adds: demu's
commands, the headers and C library DOS programs build against, and how demu
calls ddc. The DOS side of libdos - the shell, test programs - is written in C
this way, and running what ddc compiles exercises the CPU, the loader and the
DOS layer against each other.

## Compiling

```powershell
.\exe\demu.exe --cc .\examples\hello\hello.c            # writes .\examples\hello\hello.COM
.\exe\demu.exe --run .\examples\hello\hello.COM --screen
.\exe\demu.exe --cc main.c util.c -o PROG.COM           # two translation units, linked
.\exe\demu.exe --cc prog.c dos\lib\libc.c -I dos\include
.\exe\demu.exe --ccbench .\examples\bench\bench.c       # compile, run, and report the work
```

`demu --cc` compiles each C source as a translation unit and links them into
one program, named after the first source with `.COM` (or `.EXE` with
`--format exe`) unless `-o` names it:

| Option | |
|---|---|
| `-o <file>` | Where the program goes; a `.exe` name selects the small-model MZ format unless `--format` says otherwise |
| `-I <dir>` | A directory to look in for an `#include` |
| `-D name[=value]` | Defines a macro |
| `-O<n>` | 0 to 3; 2 unless given |
| `--cpu <n>` | `8086`, the default, or `386`: still 16-bit real-mode code, using what a 386 has as well |
| `--format <fmt>` | `com` (default, tiny model) or `exe` (small-model MZ `.EXE` with separate 64 KiB code and data segments) |
| `--stack <bytes>` | The stack above the program, 256 to 61440; 2048 unless given |
| `--map` | Each function kept, with its address and size, largest first |

What ddc has to say - errors and warnings, each as `file(line,column):
severity: message` with the line it is about - goes to standard error, and an
error makes demu exit 1. `demu --ccbench` takes the same options but `-o` and
`--map`, runs the program from memory with an empty folder of its own as drive
C:, removed afterwards, and reports its size, its exit code and the
instructions and cycles it took: the cost to the guest, which the host-side
`--bench` cannot see. `.\dd.ps1 bench` runs it on `examples/bench/bench.c`
([building.md](building.md)).

## A program

By default a program is the tiny model (`.COM`): code, data and stack share one
64 KiB segment, loaded at 100h. With `--format exe` (or `-o PROG.EXE`) it is the
small model (MZ `.EXE`): code has its own 64 KiB segment (`CS`) and data,
zeroed storage and stack share a separate 64 KiB segment (`DS = SS = ES`), for
128 KiB total with 16-bit near pointers. In both formats the startup shrinks
the program's memory block with INT 21h AH=4Ah, so that a program it starts or
an AH=48h allocation has somewhere to load, clears zeroed storage (which takes
no room in the file), calls `main` and exits with what it returned.

The runtime is a handful of builtins rather than a library. Every DOS
translation unit has them declared, a program may declare them again, as
libdos's do, and one the program never reaches is left out of it:

| Builtin | What it does |
|---|---|
| `__int21(ax, bx, cx, dx)`, `__int21si(ax, bx, cx, dx, si)`, `__int21di(ax, bx, cx, dx, di)` | INT 21h, returning AX; `__cf`, `__bx`, `__cx` and `__dx` then hold the carry and what DOS left in the registers |
| `__int10(ax, bx, cx, dx)` | INT 10h |
| `__int13(ax, bx, cx, dx)`, `__int13si(ax, bx, cx, dx, si)` | INT 13h |
| `__int16(ax, bx, cx, dx)` | INT 16h (BIOS keyboard), also setting `__zf` |
| `__seg()`, `__psp()` | The program's data segment (`DS`) and its PSP segment |
| `__far_copy(dst_seg, dst_off, src_seg, src_off, count)` | Copies `count` bytes between arbitrary `seg:off` addresses (for video RAM, PSP, BDA, or DOS-allocated blocks) |
| `__inb(port)`, `__outb(port, value)` | Reads or writes one byte on an x86 I/O port |
| `__args(last)` | The address of the arguments after the parameter `last`, which `<stdarg.h>` is built on |

The INT builtins put SI, DI, DS and ES back, so a variable kept in SI or DI
survives a BIOS or DOS call that changes them.

## Headers and the C library

ddc supplies no headers. `dos/include` holds the ones a DOS program includes,
declarations only: `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<stdarg.h>`,
`<stddef.h>`, `<stdint.h>`, `<stdbool.h>`, `<limits.h>`, `<ctype.h>`,
`<time.h>`, `<signal.h>`, `<unistd.h>`, `<endian.h>`, and the DOS ones,
`<conio.h>`, `<dos.h>` and `<i86.h>`.

`dos/lib/libc.c` defines the memory and string functions, `putchar`, `puts`,
`printf`, `sprintf`, `snprintf`, `fopen`, `fclose`, `fread`, `fwrite`, `fseek`,
`ftell`, `malloc`, `calloc`, `free`, `exit`, `abort`, `atoi`, `atol`, `abs`,
`labs`, `rand`, `srand` and `getenv`. It is a translation unit of its own,
compiled with the program's sources, as in the example above, or a program
that is one source includes it once (`#include <libc.c>`, with
`-I dos\include -I dos\lib`). In it, `malloc` is a bump allocator over a static
block of `HEAP_SIZE` bytes (4096 unless defined; `-D` defines it for every
source) and `free` does nothing; `getenv` always fails; `printf` handles
`%d %i %u %x %X %c %s %%` and `l`, and skips flags, width and precision; and
`fopen` in append mode moves to the end once, when the file is opened, not
before every write. What the other headers declare - `<ctype.h>`, `<conio.h>`,
`<dos.h>`, `<i86.h>`, `<time.h>`, `<unistd.h>`, `<signal.h>` - has no
definition.

`examples/shell/` and `examples/hello/` build without either: `dos.h` in
`examples/shell/` is the small DOS interface they use instead - console,
strings, files, directories and `EXEC` - for `shell.c`, a DOS command
interpreter following COMMAND.COM's command set, and `hello.c`
([tools.md](tools.md#building-dos-programs)).

`examples/xtree/` is a lightweight 8088 XTree file manager built across five C
translation units without `libc.c`, targeting real IBM PC 5150 hardware (MDA,
CGA with snow-safe writes, and EGA/VGA) as a small-model MZ `.EXE`:

```powershell
.\dd.ps1 xtree                    # build exe/XTREE.EXE and start it in dui
.\dd.ps1 xtree C:\DOS             # mount C:\DOS as drive C:
.\exe\demu.exe --cc .\examples\xtree\xtree.c .\examples\xtree\dosio.c .\examples\xtree\tree.c .\examples\xtree\screen.c .\examples\xtree\ops.c --stack 3072 -o XTREE.EXE
```

## How demu calls ddc

demu links ddc's library, the CMake target `ddc::core` declared by
[include/ddc.h](https://github.com/ZacWalk/ddc/blob/main/include/ddc.h), and
compiles in its own process: `ddc_dos_options_init`, then `ddc_dos_compile`
with the sources and a `DdcSources`, and `ddc_dos_result_free`. ddc opens no
file and starts no process. Every file it wants - a source, or a place an
`#include` may be - it asks the `DdcSources` for, and demu's reads it from the
disk, finding a name written DOS's way, with either slash and, on Linux,
whatever the case of each name. The image, the functions kept and the
diagnostics, as text and as JSON with each one's code, come back in the
result. The suite compiles from memory instead: its `DdcSources` hands ddc the
one source it holds as a string.

`cmake/dd-dependencies.json` pins ddc, and `CMakeLists.txt` fetches it only for
demu - or builds a sibling `../ddc` checkout instead
([building.md](building.md)).

## Checking it

The demu suite compiles its programs with ddc for the 8086 and for the 386,
runs the 8086's build on the strict 8086 model, which stops at anything an 8088
does not have, and the 386's on the 386, and checks what each prints and
returns. It also checks that ddc refuses, with the code that says why, what it
cannot compile for DOS: floating point at run time, a structure passed or
returned by value, a program that does not fit its 64 KiB, a function nothing
defines, `__args` of anything but a parameter, and alignment past a word.

`examples/bench/bench.c` is the yardstick for the code ddc generates: the shapes
a game's inner loops are made of, with a checksum in the exit code.
`examples/bench/roundtrip.c` takes a file through the DOS layer and back.
`tools/ddc-fingerprint.ps1` records the size and hash of what ddc makes of
these, of the shell, of `hello.c` and of `xtree`, and what the benchmark costs
to run, in `tools/ddc-fingerprint.txt`, the same on Windows and on Linux. A difference - a
new ddc pin, a sibling checkout's edits, a change to a program or a header - is
looked at and recorded again on purpose:

```powershell
.\tools\ddc-fingerprint.ps1 -Release         # compare with the record
.\tools\ddc-fingerprint.ps1 -Release -Save   # record what ddc makes now
```
