# Building and testing libdos

Windows x64, Linux and macOS, each from a checkout with `dd.ps1` / `./dd`
or with CMake's presets. The
[README](../README.md#building-and-testing) has the everyday commands; this has
the rest.

## Windows

Visual Studio's MSVC, CMake and Ninja. `dd.ps1` works in Windows PowerShell 5.1
and PowerShell 7+ and finds the toolchain itself, so no developer prompt is needed:

```powershell
.\dd.ps1 build                          # both configurations, or `debug` / `release`
.\dd.ps1 test -L libdos                 # build both, then run the suites
.\dd.ps1 test -L headless               # the same gate, no visible UI, console check counts
.\dd.ps1 run                            # build Release, then wait for dui to exit
.\dd.ps1 bench                          # compile examples/bench/bench.c with ddc and run it in demu
.\dd.ps1 bench --cpu 386                # the same, compiled for the 386
.\dd.ps1 xtree                          # build exe/XTREE.EXE with ddc and start it in dui
```

Or with CMake directly - `dd.ps1` only adds finding the toolchain:

```powershell
cmake --preset release
cmake --build --preset release
```

Binaries land in `exe/` as `dui.exe`, `demu.exe` and `dimg.exe`, `-d` for
Debug; build trees under `build/<preset>/`. The dependencies are fetched at the
revisions pinned in `cmake/dd-dependencies.json` - libdesktop's four libraries
for dui, [ddc](https://github.com/ZacWalk/ddc) for demu - or built from a
sibling `../libdesktop` or `../ddc` checkout when there is one, as configuring
says; `-DDD_SIBLINGS=OFF` builds the pins.

The labelled gates print every emulator and UI check, passing ones too, and run
`dui-agent` and `dui-mcp` ([docs/mcp.md](mcp.md),
[libdesktop's docs/mcp.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md#tests)),
which need Python 3.9 or later. After a build the suites also run directly:

```powershell
.\exe\demu.exe --test                                 # non-zero on failure
& .\exe\dui.exe -test 2>&1 | Out-Host; $LASTEXITCODE  # dui offscreen; the pipe waits for the GUI executable
ctest --preset debug -L headless -V --no-tests=error  # the gate again without rebuilding, or release
```

## Linux and macOS

GCC 13 or later (Linux) or Xcode Command Line Tools (macOS), CMake 3.24 or later,
and Ninja. dui on Linux also needs what libdesktop's Linux backend builds and links against -
Pango, libcurl, libjpeg-turbo, and the X11, Wayland and audio
development packages SDL3 builds against - which the
[CI workflow](../.github/workflows/build.yml) installs on Ubuntu. From a checkout:

```sh
./dd build                          # both configurations, or `debug` / `release`
./dd test -L libdos                 # build both, then run the suites
./dd run                            # build Release, then wait for dui to exit
./dd bench                          # compile examples/bench/bench.c with ddc and run it in demu
./dd xtree                          # build exe/XTREE.EXE with ddc and start it in dui
```

The CMake presets are `linux-debug` and `linux-release`:

```sh
cmake --preset linux-release
cmake --build --preset linux-release
ctest --preset linux-release -L libdos
```

Binaries land in `exe/` as `dui`, `demu` and `dimg`, `-d` for Debug, beside
Windows' `.exe` files. The suites also run directly: `./exe/demu --test`, and
`SDL_VIDEODRIVER=offscreen ./exe/dui -test`, which checks dui on SDL's
offscreen video driver with no display or sound device, as ctest and
`dui-agent` run it.

## dui's icon

`python tools\generate_icon.py` regenerates the DOS-terminal icon in
`apps\dui\res\dui.ico` (nine desktop sizes), `apps\dui\res\app-icon.bmp`
(128-pixel window icon on Linux under X11; Wayland takes a window's icon from a
desktop launcher instead) and `apps\dui\res\app-icon.icns` (macOS). Add
`--check` to verify without writing, or `--output tmp\icon-128.png --size 128`
to export another size. The generator uses Python 3.9+'s standard library and
its vendored `tools\iconlib.py`; neither demu nor dimg gains a desktop
dependency.
