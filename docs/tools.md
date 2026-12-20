# Using dui, demu and dimg

A build of libdos puts its three tools in `exe/` ([building.md](building.md)), and a Windows release zip holds the
same three: dui, a DOS machine in a window; demu, which runs, boots, debugs and compiles DOS programs at a terminal; and
dimg, which makes disk images and looks inside them. The examples are Windows'; on Linux and macOS run `./exe/demu`
and write paths with `/`, and on macOS dui is the bundle `exe/dui.app`.

## dui

Drop a program or a folder on the window, open one through **File**, or name one on the command line. A folder becomes
drive C:; a program's folder becomes drive C:, with the program running in it. `dui -r <dir> <program>` makes `<dir>`
drive C: and runs a program kept somewhere else, as `.\dd.ps1 xtree` does. With nothing named, the current folder is
drive C:. How DOS sees the folder - 8.3 names, aliases, the root - is [the folder host](design.md#the-folder-host)'s.

A file that is not a `.exe` or `.com` is refused before anything is mounted, so what is running carries on; a program
that will not load is reported, and the prompt stays. Where the system has no file dialog, **File**'s commands say so,
and a drop or the command line opens a program.

The machine is an 80386 under DOS 5.0. With no program running it shows a command prompt:

```
C:\>dir
C:\>cd games
C:\>game
```

The prompt is not a DOS program: it runs on the services INT 21h gives a program, so `DIR` lists what a program would
find ([DOS, mapped rather than run](design.md#dos-mapped-rather-than-run)). Its commands are DIR, TYPE, COPY, DEL, REN,
ATTRIB, CD, MD, RD, SET, PATH, ECHO, CLS, VER, VOL, DATE, TIME, BREAK, VERIFY and PAUSE, the built-in commands a
program starting `COMMAND.COM /C` has carried out, and MEM, HELP and EXIT; anything else is a program, `.COM` before
`.EXE`, and when the program ends, or the emulator stops it, the prompt is back with its exit code. EXIT closes dui. The
prompt runs no batch files, has no redirection, pipes or history, edits a line only with Backspace, and its `DIR`
ignores its switches.

The title shows the program, or `command prompt`, the video mode and its size, and `paused` while the machine is.

| Menu | Commands |
| --- | --- |
| File | Open Program... (Ctrl+O), Open Folder..., Exit (Alt+F4) |
| Machine | Reset (Ctrl+R), which goes back to the prompt; Pause (F9); Sound |
| Help | About dui |

On macOS the menus are in the menu bar, and Cmd+O and Cmd+R stand for Ctrl+O and Ctrl+R. Every key reaches the
program - Alt, Alt+key, F10 and Tab among them - but the menus' own, Ctrl+O, Ctrl+R, F9 and Alt+F4, which run their
commands. The menus are the pointer's, and the menu key opens them from the keyboard. Neither Pause nor Ctrl+Break is
mapped: **Machine > Reset** ends a program that will not end.

dui keeps no settings: it opens centred, with the sound on, every time. It has no boot mode and no save states.
`dui -test` checks dui itself, out of sight and silent: after 120 frames it checks that the window presented a frame
and that the machine's picture, lit by the prompt, reached the screen, says whether the self-check passed, and exits 0
when it did and 1 when not.

The picture is scaled by a whole number on each axis and centred, so every pixel is a solid block, at least square and
at most twice as tall as wide: near the shape it has on the display a 200-line mode is meant for. With the sound on, the
sound device paces the machine; without it, the wall clock does ([threads](design.md#threads)). Paused, nothing runs,
and the time is not caught up.

`dui -mcp [program or folder]` serves dui to an agent - a test, or a model working for you - as every libdesktop
application does: out of sight and silent unless `-mcp-ui:visible` shows the window. Its tools, permission tiers and
hooks are in [mcp.md](mcp.md), and the session they live in is
[libdesktop's agent mode](../../libdesktop/docs/mcp.md).

## demu

`demu` with no arguments lists every command and option. A first argument that does not start with `--` is a program
to run; `--boot` boots disk images; the other commands are the debugger's and the compiler's.

### Running a program

```powershell
.\exe\demu.exe [options] <program> [arguments]
```

runs a DOS program the way a command line runs a native one: to its end, with no window, its console on this one and
its exit code returned. A host folder is drive C: - `-r <dir>`, or the root of the current drive, `/` on Linux and
macOS. The [folder host](design.md#the-folder-host) keeps the program's paths inside that folder, but it is not a
security sandbox. PATH, INCLUDE, LIB, INIT, TMP, TEMP and COUNTRY are passed in with their paths moved onto drive C:,
and `-e <name>[=<value>]` passes another; an entry outside the folder, or one no DOS program could name, is left out. A
list in a variable is separated by `;` on Windows, and on Linux and macOS by `:` unless it is written DOS's way, with a
`;` or a `\`. The date is fixed at 15 June 1988, so that a build comes out the same whenever it runs; the time of day is
the host's.

The console is the terminal. On Linux and macOS it goes into raw mode once the program reads it, so a key counts as
pressed, as DOS's input status sees it, before Enter is. A read still gets a whole line, up to 4096 bytes, edited with
Backspace and Esc and echoed, ending CR LF, as the Windows console gives one; Ctrl+D on an empty line ends the input.
Ctrl+C and Ctrl+\ end demu, and the terminal is put back however demu ends.

The runner is for the 1988 MS-DOS build tools, with which [dos4z](https://github.com/ZacWalk/dos4z) builds MS-DOS
4.00. A program starting `COMMAND.COM /C` has the command carried out natively, built-in commands and redirection
included; pipes and batch files are refused, and FOR runs only built-in commands. LIB.EXE, an OS/2 bound executable
that cannot run emulated, is stood in for by an OMF library manager, which reaches files only inside drive C:, as a
program would, and exits 1, as LIB does, when one cannot be read or written; given a response file, it writes a new
library from the modules listed rather than updating the one there. The processor is the strict 8086 unless
`-cpu 8086`, `186` or `386` names another, so a tool that does what an 8088 cannot stops and says why. `-shell` reports
DOS 4.00 rather than 3.20, for COMMAND.COM; `-v` reports DOS calls and file opens on stderr; `-d` describes the
executable and exits.

```powershell
cd C:\work\src
.\exe\demu.exe -r C:\work C:\work\TOOLS\NMAKE.EXE
```

### Booting a disk

```powershell
.\exe\demu.exe --boot -a dos.img [-c hd.img] --expect "A>" --line "dir" --expect "bytes free" --screen
```

powers on an IBM PC 5150, an 8088 unless `--cpu` names another model, with disk images as its floppies (`-a`, `-b`) and
hard disks (`-c`, `-d`), and boots from A: if it has a floppy and C: if not (`--from a|c` chooses). `--mem <KB>` fits
32 to 640 KB, 640 unless given. Nothing of DOS is mapped in: the DOS on the disk brings its own INT 21h, over libdos's
BIOS ([boot mode](design.md#boot-mode)). A hard disk has the geometry its partition table implies, since each
partition ends on a cylinder, or else the one a volume's boot sector gives, or for a blank disk dimg's for its size;
`--chs h,s` gives another. It has the LBA calls, AH=41h-48h, unless `--no-lba` takes them away, so both of a DOS's
ways to a disk can be tried. `--snapshot` keeps what is written in memory and leaves the images as they were.

The steps after the options run in order: `--expect` waits for text, `--type` and `--line` type, `--key` presses a key
that is not a character - `home`, `pgdn`, `del`, `f1` to `f10` and the rest, and Shift, Ctrl or Alt with one, as the
5150's keyboard and BIOS give them (`ctrl+c` is ^C) - and `--reboot` powers off and on, keeping the disks. A key goes in
once the console has been quiet for a moment, as a person types, so a program that empties the keyboard buffer after
its prompt still gets it. `--expect` sees only what is written through INT 10h: a program writing to display memory
shows on `--screen` but not to `--expect`, which waits 120 emulated seconds unless `--timeout` says otherwise. demu
exits 0 when every step has happened and every key typed has been read, 1 when an `--expect` timed out or keys were
left unread, and 2 when the machine stopped - at an instruction an 8088 does not have, say.

The floppies are an XT's: INT 13h answers AH=08h and 15h for them, and there is no change line. INT 14h and 17h, the
serial and printer BIOS, do nothing; there is no Ctrl+Alt+Del, so a test restarts with `--reboot`; and the display
starts in mode 3. `--trace` reports BIOS calls on stderr, and `--log <file>` keeps all the console's output.

## The debugger

The emulator's tests are the C suites in `tests/` ([building.md](building.md#the-suites)); the `demu-cli` test checks
demu's own command line. demu is the debugger:

```powershell
.\exe\demu.exe --info GAME.EXE                  # the header, entry point and memory needed
.\exe\demu.exe --disasm GAME.EXE 40             # disassemble from the entry point (32 unless given)
.\exe\demu.exe --run GAME.EXE --frames 400 --bmp shot.bmp
.\exe\demu.exe --run GAME.EXE --trace           # DOS and BIOS calls as they happen
.\exe\demu.exe --run GAME.EXE --trace-tail 200  # the last instructions executed
.\exe\demu.exe --run GAME.EXE --screen --state  # text screen, registers, memory, disassembly
.\exe\demu.exe --run GAME.EXE --keys " `n" --key-delay 240 --bmp shot.bmp
.\exe\demu.exe --run GAME.EXE --wav sound.wav   # the audio the program produced
.\exe\demu.exe --run .\GAME --args "dir" --screen  # mount a folder, use the prompt
.\exe\demu.exe --bench GAME.EXE --seconds 3     # instructions a second, guest MHz
```

`--run` runs 600 frames, ten emulated seconds, unless `--frames` says otherwise. `--keys` types on the emulated
keyboard as the program runs - letters, digits, space, Enter and Esc - one every `--key-delay` frames, 60 unless given,
which gets a game past its title screen without dui. To find out why a program does not work, in order:

1. `--trace` prints each DOS and BIOS call, but the timer's and the keyboard's, with its registers and the address it
   came from. Nearly every failure shows here, as a service returning something the program did not expect.
2. `--trace-tail n` prints the last `n` instructions executed, each with its registers: for a program that gives up
   without asking for anything.
3. `--bmp file` writes the final frame. The text screen (`--screen`) means nothing in a graphics mode; the bitmap does.
4. `--state` prints the registers, memory and a disassembly window
   ([looking at a machine](design.md#looking-at-a-machine)).

## dimg

```powershell
dimg -o <image> -b <bindir> [options]   # make a floppy, or a hard disk with -hd
dimg -dir <image>                       # list the volumes and the files on them
dimg -extract <image> <path> <file>     # copy a file out: C:\DOS\FORMAT.COM
```

`-o` makes a disk that boots the DOS in `<bindir>`: a 360 KB or 1.44 MB floppy, or with `-hd` a hard disk behind
FDISK's master boot record, C: then logical drives up to Z:, laid out as DOS 4.0's FDISK and FORMAT lay one out, so
that FDISK, FORMAT and CHKDSK on the machine find what they would have made. The binaries are found in `<bindir>`
whatever the case of their names, and `-f` adds files to the root directory; two that are one 8.3 name are refused. A
hard disk image is a sparse file, taking only the room written, and dimg prints the DOSBox `imgmount` line that
matches it. `-t`, or `SOURCE_DATE_EPOCH`, fixes the files' dates and the volumes' serial numbers, so an image comes out
the same each time. `dimg -h` lists every option.

`-dir` and `-extract` read any FAT12 or FAT16 image, made by dimg or not, and letter a hard disk's partitions as DOS
4.0 does: the first primary partition of a DOS type is C:, then each logical drive of one, formatted or not. A
partition DOS gives no letter is listed with no drive to extract from, a volume of another file system is listed as
not FAT12 or FAT16, and long file names are skipped. A path given to `-extract` with no drive is on the first lettered
volume, A: or C:. What a damaged image does is in [disk images](design.md#disk-images).

dimg makes a whole image, every file in the root directory; it does not change an existing one. A hard disk always has
63 sectors a track. Making and extracting write beside the destination, and replace an existing file only after the
write has succeeded.

## Building DOS programs

`demu --cc` compiles C into a DOS `.COM` or small-model MZ `.EXE` with [ddc](../../ddc/docs/dos.md), which it embeds,
and `demu --ccbench` compiles a program, runs it and reports what it cost. [dos-programs.md](dos-programs.md) has
demu's options, the headers and C library in `dos/`, and the example programs.

```powershell
.\exe\demu.exe --cc .\examples\hello\hello.c               # writes hello.COM
.\exe\demu.exe --cc prog.c dos\lib\libc.c -I dos\include   # with the C library
```

`examples/shell/shell.c` is a small DOS command interpreter built this way - DIR, TYPE, CD, MD, RD, DEL, ECHO and a few
more - and a real DOS program, which starts others through INT 21h's EXEC, `.COM` before `.EXE`. Like dui's prompt, it
runs no batch files and has no redirection or pipes.

```powershell
.\exe\demu.exe --cc .\examples\shell\shell.c
copy .\examples\shell\shell.COM .\GAME\
.\exe\demu.exe --run .\GAME\SHELL.COM --args "dir" --screen
```

## Where this lives

| Subject | Code |
| --- | --- |
| dui's command line | `apps/dui/app.c`: `read_command_line`, `open_command_line` |
| dui opening a program or folder | `apps/dui/app.c`: `dui_open_path`, `dui_open_program_in` |
| dui's menus, title and reset | `apps/dui/app.c`: `dui_commands`, `dui_update_title`, `dui_reset` |
| dui's picture, pacing and self-check | `apps/dui/app.c`: `dui_layout_for`, `app_step`, `self_check` |
| dui's keys and agent tools | `apps/dui/keys.c`, `apps/dui/agent.c` |
| The prompt and its commands | `src/emu/shell.c`, `src/emu/command.c` |
| demu's commands and the debugger | `apps/demu/main.c`: `usage`, `demu_main`, `trace_tail`, `run_bench` |
| Running a program | `apps/demu/runner.c`, `apps/demu/lib-omf.c`, `apps/demu/terminal_posix.c`, `terminal_win.c` |
| Booting a disk | `apps/demu/boot.c`: `demu_boot_usage`, `run_steps` |
| Compiling | `apps/demu/cc.c`, `apps/demu/cc_ddc.c` |
| dimg | `apps/dimg/main.c`, over `src/disk/disk-image.c` |
