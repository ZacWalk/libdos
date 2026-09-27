# Building and testing libdos

libdos builds on Windows x64 with MSVC, on Linux with GCC and on macOS with Clang, through the `dd` wrappers
([the wrappers](../../dd/docs/build.md#the-wrappers)) or CMake's presets. The
[README](../README.md#building-and-testing) has the everyday commands; this file holds what a build makes, the suites
and what each checks, and CI.

## What a build makes

The libraries, which a project that embeds libdos links:

| Target | Alias | Header | Links |
| --- | --- | --- | --- |
| `libdos_base` | `libdos::base` | none: `src/base/dos-base.h` is internal | nothing |
| `libdos` | `libdos::libdos` | `libdos/machine.h`, `libdos/host.h`, `libdos/debug.h` | `libdos_base`; `m` off Windows |
| `libdos_disk` | `libdos::disk` | `libdos/disk-image.h` | `libdos_base` |
| `libdos_folder_host` | `libdos::folder_host` | `libdos/folder-host.h` | `libdos_base`; libdesktop's `sys`, privately |

`include/` is every library's public path, with `dd.h` beside `libdos/`. The options:

| Option | Default | What it does |
| --- | --- | --- |
| `LIBDOS_FOLDER_HOST` | on | builds `libdos_folder_host` and its tests; fetches libdesktop for `sys` |
| `LIBDOS_APPS` | on at the top level | builds demu and dimg, with their tests; fetches ddc, which demu links |
| `LIBDOS_DUI` | on at the top level | builds dui and its tests, from `cmake/dui.cmake` |
| `DD_SANITIZE` | off | AddressSanitizer, with UBSan on GCC; the `asan` presets set it |
| `DD_SIBLINGS` | on | builds a sibling checkout for its pin ([dependencies](../../dd/docs/build.md#dependencies)) |

"On at the top level" means on when libdos is the project being built, and off when another project embeds it.
`LIBDOS_APPS` and `LIBDOS_DUI` need `LIBDOS_FOLDER_HOST`, and the configure stops without it. libdesktop is fetched
when any of the three is on; ddc when `LIBDOS_APPS` is on or the tests are built, since its command line compiles the
DOS programs the suites run ([checking it](dos-programs.md#checking-it)).

The revisions pinned in `cmake/dd-dependencies.json` lack libdesktop's `sys` layer, which the folder host, demu and
dimg link, and ddc's allocator-based API, which demu calls from `apps/demu/cc_ddc.c`. A full build therefore needs the
sibling checkouts `../libdesktop` and `../ddc`. Built from the pins - in a lone clone, or with `-DDD_SIBLINGS=OFF` -
the configure stops at libdesktop unless `LIBDOS_FOLDER_HOST`, `LIBDOS_APPS` and `LIBDOS_DUI` are all off, as its
message says.

Every target is C17; the only C++ the build compiles is the `libdos-headers` check. The compiler settings come before
the dependencies are added, so libdesktop and ddc build the same way: MSVC links the static CRT, so the executables
need no redistributable, and `DD_SANITIZE` instruments the dependencies with libdos. The release flags are the
workspace's ([C targets](../../dd/docs/build.md#c-targets)); MSVC links the release executables with `/OPT:REF` and
`/OPT:ICF`.

## Core-only example

[`examples/embedding/main.c`](../examples/embedding/main.c) is a host in one file, on the public C API alone: it
makes a machine for the 386 and DOS 5 from an allocator of its own, runs a `.COM` of a few hand-assembled bytes that
prints through INT 21h function 09h, for at most 60 frames, and prints the text screen. It is built whenever libdos is
the top-level project, and the `libdos-embed-example` test checks that it exits 0 having printed `Hello from libdos`.

It needs neither libdesktop nor ddc. From the checkout, on Windows in a Visual Studio developer prompt or after
`.\dd.ps1 env`:

```text
cmake -S . -B build/core -G Ninja -DBUILD_TESTING=OFF -DLIBDOS_FOLDER_HOST=OFF -DLIBDOS_APPS=OFF -DLIBDOS_DUI=OFF
cmake --build build/core --target libdos_embed_example
```

Then run `build\core\libdos_embed_example.exe` on Windows, or `./build/core/libdos_embed_example` elsewhere.

## Windows, Linux and macOS

| System | Compiler | Presets |
| --- | --- | --- |
| Windows x64 | MSVC (`cl`) | `debug`, `asan`, `release` |
| Linux | GCC | `linux-debug`, `linux-asan`, `linux-release` |
| macOS | Clang, for macOS 14.0 and later | `macos-debug`, `macos-asan`, `macos-release` |

Each needs CMake 3.24 or later and Ninja. dui on Linux also needs the development packages libdesktop's Linux backend
builds against, which the [CI workflow](../.github/workflows/build.yml) installs on Ubuntu.

A preset builds in `build/<preset>/`, with the test programs at its top. demu, dimg and dui go to `exe/`, Debug's with
`-d` (`exe/demu-d.exe`), and on macOS dui is the bundle `dui.app`. A sanitized build keeps its own in
`build/<preset>/exe/`. The `asan` presets build Debug with `DD_SANITIZE`; the DOS programs the machine runs are guest
code, which no sanitizer sees.

## The suites

Every test is labelled `libdos` and `headless`: none shows a window or needs a sound device. Each suite of a test
program is a ctest test of its own, so `ctest -j` runs them in parallel and `-R` picks one, and each case's allocations
are tallied ([allocation](../../dd/docs/testing.md#allocation)). The suites read the DOS programs ddc compiles for them
from `build/<preset>/dos-programs/`.

| Test | What it checks |
| --- | --- |
| `libdos-base` | the string buffer, over storage too small or holding nothing |
| `libdos-cpu` | arithmetic and flags, string instructions, the 80186's and 386's additions, the models, IRQ 0 |
| `libdos-video` | the adapter's modes, planes, text and cursor; the AdLib and speaker; keys from host to BIOS |
| `libdos-dos` | memory, paths, the loader, PSP and damaged MZ files, handles, devices, COMMAND.COM /C, FCBs, searches |
| `libdos-shell` | the prompt's commands and line editing, and programs started from it |
| `libdos-programs` | the C programs ddc compiled, each run on the 8086 or 386 it is compiled for |
| `libdos-debug` | the disassembler, the captured state, and a program stepped an instruction at a time |
| `libdos-boot` | boot sectors read by CHS and LBA, the BIOS's tables, a floppy, write-protect, a restart, `__int13` |
| `libdos-disk` | FORMAT's and FDISK's layouts, damaged images, the packed results, refusals, dimg's round trip |
| `libdos-instance` | a machine in a static block or created, refused allocations, its scratch, settings and outputs |
| `libdos-host` | the host table's optional entries, a missing host, and the console, trace and INT 10h text |
| `libdos-header` | the folder host's header pulls in no system header |
| `libdos-folder` | the folder host on real folders: names, attributes, files, copies, the clock, directories, the log |
| `libdos-xtree` | XTree driven through its commands on a real folder, then started on a monochrome adapter |

`libdos_tests` runs the first eleven; a drive one of their cases needs is `tests/fake_host.c`, a whole drive in
memory. `libdos_folder_host_tests` runs the last three; a case that touches files works in a folder of its own under
the system's temporary folder, removed when the case ends, and making one first removes those that killed runs left a
day or more before ([what a test may touch](../../dd/docs/testing.md#what-a-test-may-touch)).

| Test | What it checks |
| --- | --- |
| `demu-cli` | demu's command line, as `cmake/demu-test.cmake` drives it: `--cc`, the debugger, the runner, boot mode |
| `dimg_round_trip` | dimg's images made, listed and copied from, and bad boot code refused (`cmake/dimg-test.cmake`) |
| `libdos-embed-example` | the [embedding example](#core-only-example) exits 0, having printed its greeting |
| `libdos-headers` | each public header and `dd.h` compiled alone, as C and as C++ |
| `dd-h`, `alloc-sites` | the [checks](../../dd/docs/build.md#the-checks); `apps/dui/heap.c` is the allocator allowed |
| `libdos-dui` | `dui_tests`: the layout, keys and agent queue, and the app run out of sight on the platform's loop |
| `dui_selftest` | `dui -test`: the shipped program checks its own picture after 120 frames |
| `dui-agent` | libdesktop's check of the agent session ([applications](../../dd/docs/testing.md#applications)) |
| `dui-mcp` | `tools/test_mcp_session.py`: dui's [agent tools](mcp.md), and the generic ones it relies on |

`dui-agent` and `dui-mcp` need Python 3.9 or later, and are left out without it. `demu-cli` and `dimg_round_trip` work
in `build/<preset>/demu-test/` and `dimg-test/`: a run that passes removes its folder, and one that fails leaves it to
be looked at until the next run.

The test programs also run directly, with the runner's arguments
([the runner](../../dd/docs/testing.md#the-runner)) and `--data` for the DOS programs' folder, which `dui_tests` does
not need:

```powershell
.\build\debug\libdos_tests.exe --data build\debug\dos-programs "disk.*"
.\build\debug\libdos_folder_host_tests.exe --data build\debug\dos-programs "folder.names"
.\build\debug\dui_tests.exe "dui.input"
```

## CI and releases

[`build.yml`](../.github/workflows/build.yml) makes one Release build per platform, on a push to `main`, on a
pull request, and on demand:

| Runner | Steps |
| --- | --- |
| `windows-2025-vs2026` | `.\dd.ps1 test-release` |
| `ubuntu-24.04` | libdesktop's development packages, then `./dd test-release` |
| `ubuntu-24.04-arm` | the same packages, then `./dd test-release --timeout 120` |

Debug and the sanitizers are run by hand ([AGENTS.md](../AGENTS.md#before-finishing)). No job runs on macOS. A CI
checkout has no siblings beside it, so it builds the pins ([what a build makes](#what-a-build-makes)).

A `v*` tag runs [`release.yml`](../.github/workflows/release.yml) on Windows: `.\dd.ps1 test-release`, then a zip,
`libdos-<tag>-win-x64.zip`, of `demu.exe`, `dimg.exe`, `dui.exe`, `LICENSE`, `NOTICE.md`, `README.md` and the Markdown
and screenshot in `docs/`, with its SHA-256 in a file beside it, published as a GitHub release with generated notes.
[dos4z](https://github.com/ZacWalk/dos4z)'s build downloads that zip and checks its hash.

## Generated files

- **dui's icon**: `python tools\generate_icon.py` draws it with the vendored `tools\iconlib.py`, on Python 3.9 or
  later's standard library alone, into `apps\dui\res\dui.ico` (nine sizes, 16 to 256 pixels), `app-icon.bmp` (128
  pixels, the window's icon on Linux) and `app-icon.icns` (macOS). `--check` compares without writing, and
  `--output icon.png --size 128` writes one picture of another size instead.
- **The character generator**: `tools\make-font.ps1` writes `src\emu\rom-font.c`, the 8x8 font the text modes draw
  from. Codes 0 to 127 come from a published listing of the IBM PC BIOS font, fetched from the URL `-Source` names;
  the shading and line-drawing characters above them are drawn from their geometry. `-Preview <code>` prints one
  glyph.

## Where this lives

| What | Where |
| --- | --- |
| The options, libraries, tools, DOS programs, suites and checks | `CMakeLists.txt` |
| dui's target, resources and tests | `cmake/dui.cmake` |
| The command-line tests | `cmake/demu-test.cmake`, `cmake/dimg-test.cmake`, `cmake/embed-example-test.cmake` |
| The pins | `cmake/dd-dependencies.json`, read by `cmake/dependencies.cmake` |
| The presets | `CMakePresets.json` |
| The wrappers, with `bench` and `xtree` | `dd.ps1`, `dd` |
| The test programs | `tests/libdos_tests_main.c`, `tests/folder_tests_main.c`, `tests/dui_tests_main.c` |
| The folder host's test folders | `tests/scratch.c` (`dos_scratch_make`) |
| CI and releases | `.github/workflows/build.yml`, `.github/workflows/release.yml` |
| The generated files | `tools/generate_icon.py`, `tools/iconlib.py`, `tools/make-font.ps1` |
