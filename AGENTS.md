# libdos Repository Guidance

libdos is a C++20 DOS program emulator and the tools built on it - demu, dui
and dimg - for Windows and Linux, with a DOS shell in C that demu compiles with
ddc. The [README](README.md) introduces it.

| Read | Before |
|---|---|
| [docs/design.md](docs/design.md) | changing anything in `src/`: what is and is not emulated, what each directory holds, the callback opcode, the mapping-not-emulating boundary, the plane interleave and the invariants that hold the design together |
| [docs/dos-programs.md](docs/dos-programs.md) | writing C for DOS - `shell/`, `dos/` - or changing how demu calls ddc |
| [docs/building.md](docs/building.md) | building and testing, on Windows and on Linux |
| [docs/tools.md](docs/tools.md) | running, booting and debugging a program, and what demu, dui and dimg do |

## Project Boundaries

- `src/` is platform independent. No `windows.h` or other operating system
  header, no `wchar_t` in new API, no file-system access, no threads.
- The library takes bytes and returns bytes. Reading files is the host's job,
  through `host_services` in `src/host.h` - and in boot mode through the
  `block_device`s in `src/block-device.h` a host attaches as drives.
- `app/` (dui) gets its window, drawn menu, input, audio, dialogs and file
  paths from libdesktop and calls no operating system directly. Nothing
  Win32-shaped may go into libdesktop to make it easier; see that repo's rules.
- `host/`, `cli/` (demu) and `dimg/` own what is left of the operating system:
  the file system and the console, on Windows and on Linux. The folder host,
  `host/folder-host.cpp`, is shared by dui and demu; demu's program runner adds
  the terminal (`cli/terminal-win32.cpp` or `cli/terminal-posix.cpp`), the
  fixed date and LIB's stand-in on top of it, and its boot mode the disk image
  files and the script of steps.
- `host/folder-host.h` exposes no operating system headers or handles. Its
  native files and the rest live in the implementation, so including it from
  dui does not pull the SDK across the GUI boundary. `host_header_boundary`
  checks this independently of the emulator suite.
- demu compiles C for DOS with ddc, linked as its library `ddc::core` and
  pinned in `cmake/dd-dependencies.json`. ddc opens no files: demu hands it
  the sources and what they include through a `DdcSources` in
  `cli/main.cpp`, the way a host supplies the drive. ddc is changed in its own
  repository, under its own rules, and owns the C it accepts
  ([its docs/dos.md](https://github.com/ZacWalk/ddc/blob/main/docs/dos.md)).
- `disk/` is platform independent as well and opens no files either: a caller
  hands in the boot code and the files' bytes, and a `disk_sink` or
  `disk_source` for the sectors. The files are `dimg/`'s.
- `shell/` and `dos/` are C for the emulated machine, not for the host. ddc
  compiles them, so they use the C it accepts for DOS - no floating point at
  run time and no structure passed by value - against the headers and the
  library in `dos/` ([docs/dos-programs.md](docs/dos-programs.md)).
- When dui or demu needs a new capability, expose a platform-neutral operation
  from `machine.h` rather than reaching into `machine_state`.

### The host

The folder host is standard C++ - `<filesystem>`, `<chrono>` - plus one small
file for each system behind `host/host-os.h`: `host-win32.cpp` and
`host-posix.cpp` open files the way DOS without SHARE opens them, keep the
attributes the C++ library has no word for, and give local time. A port to
another system is another such file, never a dependency on the desktop UI
layer, which would pull its entry-point details into demu. What DOS sees of a
folder is Windows' behaviour - 8.3 names in upper case found whatever their
case, Windows-style aliases for long names, FindFirstFile's wildcards and its
listing order, the attributes - described in
[docs/design.md](docs/design.md#the-folder-host) and pinned by
`test_folder_host` against a real folder: a change to it starts from that
test, on both systems.

## Coding Guidelines

- C++20, existing naming (`snake_case` types and functions).
- `.clang-format` is the layout: tabs, Allman braces, 120 columns. It covers
  the C that ddc compiles - `shell/` and `dos/` - as well, since layout does
  not change what ddc emits (`tools/ddc-fingerprint.ps1` checks). Visual
  Studio installs clang-format in `VC\Tools\Llvm\x64\bin`;
  `.\dd.ps1 fmt` finds it only on PATH and formats `include`, `src` and
  `tests`, which here is `src` alone, so run `clang-format -i` on the other
  directories' files too. `.clang-format-ignore` keeps it off
  `src/rom-font.cpp` and dd's templates, and a table laid out by hand -
  opcode rows, BIOS and keyboard data, a run of one-line dispatches - is fenced
  with `// clang-format off` and `// clang-format on`.
- Every target compiles without warnings, at `/W4` with MSVC and at `-Wall
  -Wextra` with GCC, and `.clang-tidy` names the bug-finding and performance
  checks the code is kept clean against. A deliberate exception is a
  `NOLINT(check): reason` on its line or the line above.
- Keep it compact. Add an abstraction only when it improves the library API or
  removes real duplication.
- `src/rom-font.cpp` is generated data. Never hand-edit it; run
  `tools/make-font.ps1`.
- Never edit anything under `build/` or `exe/`.
- On Windows, Debug and Release both link the static CRT (`/MTd`, `/MT`), set
  once in `CMakeLists.txt` before the dependencies are pulled in so they are
  built the same way. Changing it breaks the link.

## Build And Validation

The commands are in [docs/building.md](docs/building.md).
The [dd](https://github.com/ZacWalk/dd) build driver is vendored unmodified as
`dd.ps1` and `.dd/`, with file hashes recorded in
[docs/dd-upstream.json](docs/dd-upstream.json); never edit either. Project
settings live in `dd.psd1`; the two dependencies, libdesktop for dui and ddc
for demu, are pinned in `cmake/dd-dependencies.json`, which `CMakeLists.txt`
reads through dd's `dd_dependency_arguments`.
`.\dd.ps1 commands --json` lists this project's own commands. dd's
[two modes](https://github.com/ZacWalk/dd/blob/main/docs/mcp.md#two-modes) —
CLI, and MCP for an MCP client — and its
[commands](https://github.com/ZacWalk/dd/blob/main/docs/cli.md#commands) are
documented in its own repository.

- A green build proves nothing on its own - run `.\dd.ps1 test --label
  libdos`. It runs the host-header boundary check, the demu behavioural suite,
  dimg's round trip, dui's offscreen self-check and its agent session, in both
  configurations. On Linux `pwsh ./dd.ps1 test --label libdos` runs the same
  five, dui's on SDL's offscreen video driver.
- A change to `host/`, `cli/`, `dimg/` or the CMake files is checked on both
  systems: they are where Windows and Linux part.
- Do not launch the GUI to verify a change - hence `--label libdos`, which
  leaves out the smoke check that opens dui's window. `dui.exe -test` is the
  headless form and `dd.ps1 run` is for the human.
- There is no separate unit-test binary; a new check of `src/`, `disk/` or of
  the C ddc compiles for libdos goes in the demu suite.
- `tools/ddc-fingerprint.ps1` says whether a change - a new ddc pin, a sibling
  checkout's edits, or `shell/` and `dos/` themselves - changed what ddc makes
  of libdos's DOS programs; a difference is looked at and recorded again on
  purpose ([docs/dos-programs.md](docs/dos-programs.md#checking-it)).
- A sibling `../libdesktop` or `../ddc` checkout, when there is one, replaces
  the revision pinned in `cmake/dd-dependencies.json`, so a green local build
  says nothing about the pin; `-DDD_SIBLINGS=OFF` builds the pins.
  After changing either, push it and re-pin here with
  `.\dd.ps1 dep update <name> --ref <commit>`.
- A tag `vX.Y.Z` on `main` releases: `.github/workflows/release.yml` builds and
  tests both configurations and publishes `libdos-vX.Y.Z-win-x64.zip` (demu,
  dimg and dui, Release) with its SHA-256. dos4z pins both the version and that
  hash in `make-dos.ps1`, so moving it to a new release means changing the two
  together there.

## Debugging A Program That Does Not Work

This is most of the work, and demu exists for it. Work through the
[debugger's steps](docs/tools.md#the-debugger-and-the-test-suite) in order:
`--trace`, then `--trace-tail`, then `--bmp`, then `--state`.

## What The Tests Pin

`cli/main.cpp` is the contract. Before "fixing" an emulation detail, check
whether a test already encodes the current behaviour. Its `test_*` functions
cover the CPU and the processor models, interrupts and the timer, video memory
and modes, DOS memory, paths, handles and services, both loaders, COMMAND.COM
/C, the native prompt and programs run from it, the keyboard, sound, C
compiled by ddc - programs built for the 8086 and run on the strict 8086, and
for the 386 and run on the 386, one taking files through a host folder and
exiting from below `main`, and what ddc refuses for DOS, by its codes - the
disassembler the debugger depends on, disk images and boot mode, and the
folder host against a real folder (`test_folder_host`). `dimg_round_trip`
makes a floppy and a hard disk with dimg and reads them back. dui's offscreen
self-check is `run_offscreen` in `app/main.cpp`, and `dui-agent` drives its
agent session with libdesktop's smoke test. Nothing checks the planar
read modes and colour compare, CGA rendering, the MCB chain as a program walks
it, the output of `--trace`, `--info` and `--state`, demu's terminal,
`dos/lib/libc.c`, or `shell/shell.c`, which only the fingerprint compiles.

The suite cannot see the biggest consumer: demu builds MS-DOS 4.00 in
[dos4z](https://github.com/ZacWalk/dos4z) with the original 1988 toolchain,
and a change to `src/dos.cpp`, `src/command.cpp` or `src/cpu.cpp` should still
produce every one of that build's binaries byte for byte. dos4z's
`make-dos.ps1 -LibdosPath ..\libdos` builds with this checkout's demu, and its
disk images with this checkout's dimg; its `test-boot.ps1 -LibdosPath ..\libdos`
boots the result with `demu --boot` - floppies, hard disks by CHS and by LBA,
FDISK and FORMAT - and is the gate for `src/bios.cpp` and `cli/boot.cpp`.