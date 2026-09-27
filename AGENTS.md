# libdos

libdos (`dos_`) emulates a PC for DOS programs in C17 on Windows, Linux and macOS. It supplies a folder host on
libdesktop's `sys`, demu with embedded ddc, dimg for disk images, and dui for the windowed machine. Shared rules
are in [dd's docs](../dd/README.md).

## Commands

Run from the repository root: `.\dd.ps1 <command>` in PowerShell on Windows, `./dd <command>` on Linux and macOS.

| Task | Command |
| --- | --- |
| Build Debug and Release | `.\dd.ps1 build` (`debug` or `release` for one) |
| Test, headless | `.\dd.ps1 test-debug` (`test-release`, `test` for both) |
| One CTest suite | `ctest --preset debug -R libdos-disk` (`linux-debug` or `macos-debug` elsewhere) |
| One case | `.\build\debug\libdos_tests.exe --data .\build\debug\dos-programs dos.command_line` |
| Sanitizers | `.\dd.ps1 asan` |
| Format | `.\dd.ps1 fmt`, and `clang-format -i` on what you changed in `examples/` and `dos/` |
| Run dui | `.\dd.ps1 run` (`-gpu`, `-cpu` pass through) |
| Time ddc's code | `.\dd.ps1 bench [<file.c>] [<options>]`: `demu --ccbench`, on `examples\bench\bench.c` by default |
| XTree in dui | `.\dd.ps1 xtree [<folder>]`: compiles `examples\xtree\` to `exe\XTREE.EXE`, runs it on the folder |
| What ddc makes | `.\tools\ddc-fingerprint.ps1` (`-Save` records it; `-Release` runs `exe\demu.exe`, not `demu-d.exe`) |
| Analysis | `..\tools\analyze.ps1 -Project libdos` (`-Tidy` adds `.clang-tidy`) |

Test runners take `--list` and `suite.case` globs, e.g. `.\build\debug\libdos_tests.exe --data .\build\debug\dos-programs "disk.*"`.
demu, dimg and dui go to `exe\`, with `-d` for Debug ([building](docs/building.md)).

## Layout

- `include/libdos/` is the public ABI; `src/emu/machine-state.h` holds the entire emulated PC, and
  `src/emu/dos.c` and `src/emu/command.c` implement mapped DOS and COMMAND.COM built-ins.
- `dos/include/` and `dos/lib/` serve DOS builds; `examples/` and `tests/dos/` are guest code except for
  the native host in `examples/embedding/`.
- `tests/suites.h` and `tests/folder_suites.h` list the suites; `tests/fake_host.c` supplies an in-memory host.
- See [the source map](docs/design.md#where-this-lives) for machine and app implementation files.

## Rules

- **Host boundary:** `src/base/`, `src/emu/` and `src/disk/` reach no file, window, clock or thread; use
  `dos_host` for files and `dos_drive` for disks (`include/libdos/host.h`).
- **Folder host ABI:** `src/host/folder-host.c` uses `sys`, but `include/libdos/folder-host.h` must not expose it
  (`tests/host_header_tests.c`).
- **Machine ABI:** `dos_machine` is opaque outside `src/emu/`; expose new operations through `include/libdos/machine.h`.
- **Instances:** `dos_machine` and `dos_folder_host` each live in one block, sized by their `_size` function and
  initialized by `_init` or allocated by `_create`
  ([instances](../dd/docs/memory.md#instances-one-block)).
- **Allocator:** demu and dimg use `sys_heap_allocator()`; `alloc-sites` permits direct CRT allocation only in
  `apps/dui/heap.c` ([the allocator](../dd/docs/memory.md#the-allocator)).
- **Disk and executable input:** read untrusted bytes (MZ headers, boot sectors, disk image tables) through `dd_reader`
  ([safety rules](../dd/docs/memory.md#safety-rules)).
- **Thread ownership:** each machine and folder host stays on one thread without locks; dui runs them on its loop,
  which agent tools must not block ([design](docs/design.md#threads)).
- **System calls:** keep them in the tools' fenced files: `terminal_win.c`, `terminal_posix.c`, `cc_ddc.c`,
  `sparse_win.c`, `sparse_posix.c` ([fenced files](../dd/docs/c.md#the-operating-system-and-fenced-files)).
- **Guest C:** use [ddc's DOS dialect](../ddc/docs/dos.md) and libdos's [guest headers and libc](docs/dos-programs.md).
- **Tests:** put cases in `tests/<area>_tests.c`, with allocations tallied
  ([allocation](../dd/docs/testing.md#allocation)); a DOS program it runs goes in `tests/dos/`, with a
  `libdos_dos_program` line in `CMakeLists.txt`, and is read with `dos_test_program`.
- **Agent tools:** add them in `apps/dui/agent.c` and document them in [docs/mcp.md](docs/mcp.md).
- **Vendored dd:** change the [master and sync](../dd/docs/dd-h.md#changing-it), not `include/dd.h` or `tests/dd_test.h`.
- **Windows CRT:** set the static CRT in `CMakeLists.txt` before fetching dependencies so they match.

## Boundaries

- **Always:** debug a DOS program with demu's [debugger](docs/tools.md#the-debugger) - `--trace`, `--trace-tail`,
  `--bmp`, `--state` - before changing the machine; check what a suite pins before changing what it emulates.
- **Ask first:** a public header in `include/libdos/`, a pin in `cmake/dd-dependencies.json`, `dd.h`,
  `.clang-format` or `.clang-tidy`, and re-recording `tools/ddc-fingerprint.txt`.
- **Never:** edit `src/emu/rom-font.c`; run `tools/make-font.ps1`, which generates it.
- **Never:** reformat `tests/dos/`, which `.clang-format-ignore` keeps as written because ddc's code generator is tested
  on its shapes; change only the lines a fix needs.
- **Never:** edit `build/` or `exe/`; change the source and build.

## Before finishing

1. Build: `.\dd.ps1 build`. Warnings are errors.
2. Test what the change touches: `ctest --preset debug -R <test>`; then `.\dd.ps1 test`.
3. Sanitizers, which CI does not run: `.\dd.ps1 asan -L headless`, and `./dd asan -L headless` on Linux or in WSL.
   Format: `.\dd.ps1 fmt`, and `clang-format -i` on changed files in `examples/` and `dos/`.
4. Run `.\tools\ddc-fingerprint.ps1` after a change to `examples/`, `dos/` or ddc; run
   `..\tools\analyze.ps1 -Project libdos` after a change to the C. `src/host/`, `tests/scratch.c` and the CMake files
   are where Windows and POSIX part: test a change to them on both, or say which you did not.
5. Report the commands you ran, what failed, and the platforms you did not check.

## Documents

| Read | When |
| --- | --- |
| [docs/design.md](docs/design.md) | before changing the machine, the folder host, disk images or dui's run |
| [docs/building.md](docs/building.md) | building, the suites and what each checks, CI and releases |
| [docs/tools.md](docs/tools.md) | running, booting and debugging a program with demu, dui and dimg |
| [docs/dos-programs.md](docs/dos-programs.md) | writing C for DOS: `examples/`, `dos/`, `tests/dos/` |
| [docs/mcp.md](docs/mcp.md) | changing dui's agent tools |
| [../dd/docs/memory.md](../dd/docs/memory.md) | before allocating, or handing data to another thread |
| [../dd/docs/apps.md](../dd/docs/apps.md) | before changing dui's views, commands or run |
| [../dd/docs/build.md](../dd/docs/build.md) | the wrappers, the pins and the siblings that replace them |
