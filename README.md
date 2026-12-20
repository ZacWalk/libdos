# libdos

[![Build](https://github.com/ZacWalk/libdos/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/libdos/actions/workflows/build.yml)

libdos is an embeddable C17 emulator for 16-bit DOS programs on Windows,
Linux and macOS. In program mode it maps BIOS and DOS calls to the host and
can present a folder as drive `C:`. No DOS installation or disk image is
needed. Boot mode emulates an IBM PC that boots a DOS system from disk images.

![The dui window showing the Battle Chess board in VGA mode](docs/screenshot.png)

*Battle Chess (Interplay, 1988) running in dui.*

libdos supports 8086 and 80186 code and 16-bit forms of 80386 instructions,
CGA/EGA/VGA, AdLib and PC speaker sound. It does not support DOS extenders,
protected mode or Sound Blaster. See the [compatibility details](docs/design.md#what-it-emulates).

## The tools

- **dui** runs DOS games and utilities in a window, for example `dui GAME.EXE`.
  Use `dui -mcp` to [drive it headlessly](docs/mcp.md).
- **demu** runs DOS programs in the console, traces and debugs them, and compiles
  16-bit DOS C with [ddc](../ddc/README.md). It also boots disk
  images and runs the original toolchain for [dos4z](https://github.com/ZacWalk/dos4z).
- **dimg** creates bootable FAT floppy and hard disk images and lists or
  extracts their files.

See the [tool guide](docs/tools.md) and [Windows x64 release downloads](https://github.com/ZacWalk/libdos/releases).
The folder host is not a security sandbox; use trusted DOS programs.

## Using it

Include `libdos/machine.h` and link `libdos::libdos`. The caller supplies memory
or an allocator, and optionally a host for file access. The
[native C embedding example](examples/embedding/main.c)
[builds without fetching dependencies](docs/building.md#core-only-example)
and runs a small DOS program to completion. For disk images and folder-backed
drives, see `libdos::disk` and `libdos::folder_host` in the [build guide](docs/building.md).
For guest programs written in C, see the [DOS examples](docs/dos-programs.md).

## Building and testing

**A full source build needs the sibling checkouts** `../libdesktop`, for its C
`sys` layer, and `../ddc`, for its allocator-based C API, which the pinned
revisions lack. See [build prerequisites and options](docs/building.md).

On Windows, `dd.ps1` finds Visual Studio's MSVC, CMake and Ninja:

```powershell
.\dd.ps1 build             # Debug and Release
.\dd.ps1 test -L libdos    # build and run the suites, Debug then Release
```

On Linux (GCC 13+) and macOS (Xcode Command Line Tools):

```sh
./dd build
./dd test -L libdos
```

Tests run headlessly and report results in the console.

## Licence

MIT - see [LICENSE](LICENSE). Where parts of it came from, including the CPU
core's descent from the reenigne project, is in [NOTICE.md](NOTICE.md).
`libdos_folder_host` and the applications link [libdesktop](../libdesktop/README.md),
which is licensed under the Mozilla Public License 2.0: anyone distributing them -
including the executables in each release zip - must tell their recipients where to
get libdesktop's source code, including any changes made to it. demu includes
[ddc](../ddc/README.md), which is MIT-licensed too.
`tools/iconlib.py` is vendored from libdesktop under libdesktop's licence.
