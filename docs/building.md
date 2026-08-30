# Building and testing libdos

Windows x64 and Linux x64, each from a checkout with the vendored
[dd](https://github.com/ZacWalk/dd) driver or with CMake's presets. The
[README](../README.md#building-and-testing) has the everyday commands; this has
the rest.

## Windows

PowerShell 7.4 or later and Visual Studio's MSVC, CMake and Ninja. dd finds
the toolchain itself, so no developer prompt is needed:

```powershell
.\dd.ps1 build                          # both configurations, or name debug or release
.\dd.ps1 test --label libdos            # build both, then run the suites
.\dd.ps1 test --label headless          # the same gate, no visible UI, console check counts
.\dd.ps1 run                            # build Release, then wait for dui to exit
.\dd.ps1 run cli '--' --info GAME.EXE   # run demu with its own arguments
.\dd.ps1 bench                          # compile dos/bench/bench.c with ddc and run it in demu
.\dd.ps1 bench --cpu 386                # the same, compiled for the 386
```

The `'--'` is quoted because PowerShell removes a bare `--` from a script's
arguments, and dd then takes demu's options as its own. Without `--label`,
`dd test` also opens dui's window for a moment as a smoke check.
`.\dd.ps1 commands --json` lists the project's own commands.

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
`dui-agent`, libdesktop's smoke test of dui's agent session
([its docs/agent.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/agent.md#tests)),
which needs Python 3.9 or later. After a build the suites also run directly:

```powershell
.\exe\demu.exe --test                                 # non-zero on failure
& .\exe\dui.exe -test 2>&1 | Out-Host; $LASTEXITCODE  # dui offscreen; the pipe waits for the GUI executable
ctest --preset debug -L headless -V --no-tests=error  # the gate again without rebuilding, or release
```

## Linux

GCC 13 or later, CMake 3.24 or later, Ninja, and PowerShell 7.4 or later for
dd. dui also needs what libdesktop's Linux backend builds and links against -
Pango, libcurl, libjpeg-turbo, libmtp, and the X11, Wayland and audio
development packages SDL3 builds against - which the
[CI workflow](../.github/workflows/build.yml) installs on Ubuntu. From a checkout:

```sh
pwsh ./dd.ps1 build                          # both configurations, or name debug or release
pwsh ./dd.ps1 test --label libdos            # build both, then run the suites
pwsh ./dd.ps1 run cli -- --info GAME.EXE     # run demu with its own arguments
pwsh ./dd.ps1 bench                          # compile dos/bench/bench.c with ddc and run it in demu
```

dd builds and tests dui with the rest, but its Linux targets are demu and
dimg alone - it has no GUI target for Linux yet - so dui is started directly,
`./exe/dui`, rather than with `dd run`. The CMake presets are
`linux-debug` and `linux-release`:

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
`app\res\dui.ico`, in nine desktop sizes, and the 128-pixel
`app\res\app-icon.bmp` that is dui's window icon on Linux under X11 (Wayland
takes a window's icon from a desktop launcher instead). Add `--check` to
verify without writing, or `--output tmp\icon-128.png --size 128` to export
another size. The generator uses Python 3.9+'s standard library and its
vendored `tools\iconlib.py`; neither demu nor dimg gains a desktop dependency.
