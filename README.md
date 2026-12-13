# libdos

[![Build](https://github.com/ZacWalk/libdos/actions/workflows/build.yml/badge.svg)](https://github.com/ZacWalk/libdos/actions/workflows/build.yml)

An embeddable DOS emulator library, and the tools built on it, for Windows,
Linux and macOS:

- **dui**, the windowed app: open a folder with a DOS game and play.
- **demu** runs a DOS program headlessly from the command line, its console on
  stdout and its exit code returned, and is the debugger, the test suite and a
  C compiler for 16-bit DOS through [ddc](https://github.com/ZacWalk/ddc). It
  builds [dos4z](https://github.com/ZacWalk/dos4z) - MS-DOS 4.00 from source
  with the original 1988 toolchain - and boots the result to test it.
- **dimg** makes bootable DOS disk images - a floppy, or a hard disk
  partitioned and formatted as DOS 4.0's FDISK and FORMAT leave one - and lists
  or copies out their files.
- `examples/` holds 16-bit DOS C programs built with demu: `shell/` (a DOS
  command interpreter), `xtree/` (a lightweight 8088 XTree file manager built as
  a small-model MZ `.EXE` for real IBM PC 5150 hardware and libdos), `hello/`
  and `bench/`.

libdos is not a PC emulator with DOS installed on it. It emulates the hardware
a program talks to - the CPU, the VGA, the timer, the AdLib - and *maps* the
software interfaces, INT 21h and the BIOS, onto the host, as Wine maps Win32
onto Linux: no DOS kernel in memory and no disk image, the folder you open is
drive C:. Boot mode is the exception, for testing a DOS: an IBM PC with nothing
mapped in boots whatever is on its disk images.

![dui running Battle Chess, a VGA DOS game, at its 3D chessboard](docs/screenshot.png)

*Battle Chess (Interplay, 1988) in dui, its 320x200 VGA picture scaled three
times across and four down.*

## What it emulates

| Part | Coverage |
|------|----------|
| CPU | 8086 and 80186, and the 80386's two-byte opcodes in their 16-bit forms |
| Memory | The 1 MiB real-mode address space, with DOS's MCB chain, PSP and environment block in program mode; 32 to 640 KB of conventional RAM in boot mode |
| VGA, EGA, CGA | Text modes, CGA 04h-06h, EGA 0Dh-10h and VGA 11h-13h, with the graphics controller, the DAC and the palette |
| Timer, interrupts, keyboard | The 8253, two 8259s and the 8042, with the BIOS keyboard buffer |
| Sound | AdLib (OPL2) and the PC speaker |
| Mouse | The INT 33h driver, with an on-screen pointer |
| DOS | INT 21h - console, files and handles, directories, memory, `EXEC` - COMMAND.COM /C, and the MZ and COM loader |
| Disks | In boot mode only: INT 13h over disk images, and INT 19h booting from them |

Not emulated: 32-bit code and protected mode, so no DOS extender; the x87;
Sound Blaster and MIDI; VESA; a joystick; and parts of DOS, such as most FCB
calls, SHARE and Ctrl+C. [docs/design.md](docs/design.md#what-it-emulates) has
the detail.

## The tools

```powershell
dui GAME\WL.EXE                                  # play it in a window, its folder as drive C:
dui -mcp GAME\WL.EXE                             # serve that window to an agent, out of sight
demu GAME.EXE                                    # run it in the console, headlessly
demu --run GAME.EXE --trace                      # every DOS and BIOS call it makes
demu --cc prog.c                                 # compile C into prog.COM
demu --boot -a dos.img --expect "A>" --screen    # boot a disk image and script it
dimg -o dos.img -b <bindir>                      # make a floppy that boots the DOS in <bindir>
```

Each [release](https://github.com/ZacWalk/libdos/releases) has the three for
Windows x64 in a zip with its SHA-256, which dos4z's build downloads.
Boot scripts can set RAM with `--mem` (default 640 KB) and send named keys
and combinations such as `--key Home`, `--key Shift+F1` or `--key Ctrl+C`.
[docs/tools.md](docs/tools.md) covers each in full.

## Using it

Link the `libdos` CMake target and include `machine.h`. A host implements
`host_services` from `src/emu/host.h` to decide what the emulated drive is -
`src/host/folder-host.cpp` is a complete one over a folder - and steps the machine
a frame at a time:

```cpp
#include "machine.h"

machine pc;
pc.set_host(&my_host);                         // decides what drive C: is
pc.set_render_enabled(true);
pc.set_audio_enabled(true);
pc.load_program(image.data(), uint32_t(image.size()), "C:\\GAME.EXE", "");

while (!pc.exited())                           // the host's frame loop, 60 a second
{
	pc.exec(pc.cycles_per_frame());
	const uint32_t* pixels = pc.framebuffer();   // pc.width() x pc.height()
	pc.generate_audio(samples, 44100 / 60);      // a frame of 44.1 kHz mono
}
```

`apps/dui/main.cpp` is a complete host application. For boot mode, implement
`block_device` from `src/emu/block-device.h` over wherever the disk's sectors live,
`attach_disk` it and `power_on`; `apps/demu/boot.cpp` does that with image files.

Pulled into another CMake project - with `add_subdirectory` or `FetchContent` -
libdos builds only its libraries: `libdos`, `libdos_disk` (disk images) and
`libdos_host` (the folder host). `LIBDOS_BUILD_TOOLS` and `LIBDOS_BUILD_APP`
turn demu and dimg, and dui, on; they default to on only when libdos is the
top-level project, and only demu fetches ddc and only dui libdesktop.

## Building and testing

On Windows, with Visual Studio's MSVC, CMake and Ninja, which `dd.ps1` finds itself:

```powershell
.\dd.ps1 build             # Debug and Release
.\dd.ps1 test -L libdos    # build both, then run the suites
.\dd.ps1 run               # build Release, then wait for dui to exit
```

On Linux (GCC 13+) and macOS (Xcode Command Line Tools), build with `./dd`
or CMake's presets (`linux-release`, `macos-release`); Linux dui needs the
development packages libdesktop's Linux backend builds against, which the
[CI workflow](.github/workflows/build.yml) installs:

```sh
cmake --preset linux-release && cmake --build --preset linux-release   # or macos-release
ctest --preset linux-release -L libdos
./exe/dui                         # start dui
```

Binaries land in `exe/`. [docs/building.md](docs/building.md) has the rest: dd
on Linux, the presets, running the suites directly, and the benchmark.

## Documentation

- [docs/tools.md](docs/tools.md) - using dui, demu and dimg, and building DOS
  programs.
- [docs/mcp.md](docs/mcp.md) - registering and driving dui as an MCP server.
- [docs/building.md](docs/building.md) - building and testing on Windows and
  Linux.
- [docs/design.md](docs/design.md) - what it emulates and how, and what each
  directory holds.
- [docs/dos-programs.md](docs/dos-programs.md) - building DOS programs with ddc.
- [NOTICE.md](NOTICE.md) - where parts of it came from.
- [AGENTS.md](AGENTS.md) - rules for contributors and coding agents.

## Licence

MIT - see [LICENSE](LICENSE). Where parts of it came from, including the CPU
core's descent from the reenigne project, is in [NOTICE.md](NOTICE.md). dui
includes [libdesktop](https://github.com/ZacWalk/libdesktop), which is licensed
under the Mozilla Public License 2.0: anyone distributing dui - including the
`dui.exe` in each release zip - must tell its recipients where to get
libdesktop's source code, including any changes made to it. demu and dimg do
not link it. demu includes [ddc](https://github.com/ZacWalk/ddc), which is
MIT-licensed too. `tools/iconlib.py` is vendored from libdesktop under the same
licence.
