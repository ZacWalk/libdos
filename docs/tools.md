# Using demu, dui and dimg

The three executables a build puts in `exe/` and every release zip holds
([building.md](building.md)). The examples are Windows'; on Linux use
`./exe/demu` and `/` in paths.

## dui

Drop a program or a folder onto the window, open one through **File**, or pass
one on the command line: its folder becomes drive C:, and nothing outside it is
reachable. Pass `-r <dir> <program>` to mount `<dir>` as drive C: while running
a program stored elsewhere (as `.\dd.ps1 xtree` does). DOS sees the folder the
same way on Windows and Linux - 8.3 names found whatever their case, long names
by an alias ([the folder host](design.md#the-folder-host)). A file that is not
a `.exe` or `.com` is refused, leaving what runs alone. On Linux dui runs on
libdesktop's SDL3 backend, with its drawn Open dialogs.

With no program running you get a command prompt:

```
C:\>dir
C:\>cd wasteland
C:\>wl
```

It has COMMAND.COM's built-in commands - DIR, CD, COPY, DEL, REN, TYPE, ATTRIB
and the rest - plus MEM, HELP and EXIT; anything else is a program to run,
`.COM` before `.EXE`, and when it ends you are back at the prompt. The prompt is
not a DOS program but uses the host services INT 21h does, so `DIR` lists
exactly what a program finds. It runs no batch files, has no redirection, pipes
or history, edits a line only with Backspace, and its `DIR` ignores `/W` and
`/P`.

The title bar shows the program, the video mode and whether the machine is
paused.

| Menu | |
|---|---|
| File | Open Program (Ctrl+O), Open Folder, Exit |
| Machine | Reset to the prompt (Ctrl+R), Pause (F9), Sound |
| Help | About dui |

Alt, Alt+key and F10 belong to the menu bar and never reach the program, and
neither Pause nor Ctrl+Break is mapped: **Machine > Reset** ends a program that
will not. dui has no boot mode or save states, and remembers neither its window
placement nor the sound setting.

The picture is scaled by a whole number on each axis and centred, so every
pixel is a solid block, at least square and at most twice as tall as wide -
roughly its shape on the display a 200-line mode was written for.

The sound card paces emulation: a frame runs whenever the audio stream has room
for its sound. With sound off, or a stream that refuses a frame it had room
for, the wall clock paces it instead, silent. Paused, it stands still, and the
time is not caught up.

`dui -mcp [program or folder]` serves dui's window to an agent - a test, or a
model working for you - as every libdesktop application does
([docs/mcp.md](mcp.md) and
[libdesktop's docs/mcp.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md)):
out of sight and silent unless `-mcp-ui:visible` asks for the window. It adds
`dos_open`, `dos_type`, `dos_wait`, `dos_mouse`, `dos_step` and `dos_debug` so
an agent can launch, drive, wait on and debug DOS programs directly.

## demu

`demu` with no arguments lists every command and option.

### Running a program

```powershell
.\exe\demu.exe [options] <program> [arguments]
```

runs a DOS program the way a command line runs a native one: headlessly, to
its end, with its console on stdin, stdout and stderr and its exit code
returned. A host directory is drive C: - `-r <dir>`, or the root of the current
drive, `/` on Linux - and nothing outside it can be reached. PATH, INCLUDE,
LIB, INIT, TMP, TEMP and COUNTRY are passed in with their paths moved onto that
drive (`-e` adds more), and an entry no DOS program could use, outside the
drive or with a long name, is left out. On Linux a list in a variable is
separated by `:`, unless it is written DOS's way - `C:\INC;C:\LIB` - when it
is passed as it is. The date is fixed, 15 June 1988, so a build comes out the
same whenever it runs.

The console is the system's own terminal. On Linux it is put into raw mode once
the program reads it, so a key counts as pressed - DOS's input status - before
Enter is; a read still gets a whole line, edited with Backspace and Esc and
echoed, ending CR LF, as the Windows console gives one, and Ctrl+D on an empty
line is the end of the input. Ctrl+C still ends demu, and the terminal is put
back however demu ends.

That is what builds [dos4z](https://github.com/ZacWalk/dos4z) - MS-DOS 4.00
from its source, with the original MASM 5.10, CL 5.10, LINK 3.65 and NMAKE.
NMAKE starting COMMAND.COM /C is carried out natively, built-in commands,
redirection and all; pipes and batch files are refused, and FOR runs only
built-in commands. LIB.EXE, an OS/2 bound executable, is stood in for by an
OMF library manager, which reaches files only under `-r` as a program would and
fails as LIB does when one cannot be read or written; given a response file,
it writes a new library from the modules listed rather than updating the one
there. The processor is a strict 8086 unless `-cpu` says otherwise, so a tool
doing something an 8088 cannot stops with the reason, rather than quietly
doing it.

```powershell
cd C:\src\dos4z\dos\BOOT
demu -r C:\src\dos4z C:\src\dos4z\dos\TOOLS\NMAKE.EXE
```

### Booting a disk

```powershell
demu --boot -a dos.img [-c hd.img] --expect "A>" --line "dir" --expect "bytes free" --screen
```

powers on an IBM PC 5150 - an 8088 at 4.77 MHz, 640 KB unless `--mem <KB>`
sets a smaller size (32 to 640 KB: INT 12h reports it and nothing answers
in the gap before video memory), the ROM's model byte and date - with disk
images as its floppies (`-a`, `-b`) and hard disks (`-c`, `-d`), and boots
from A: if it has a floppy and C: if not. Nothing is mapped in: the DOS on
the disk brings its own INT 21h, and the BIOS under it is libdos's, with
INT 13h reading and writing the images. A hard disk has the
geometry its partition table was made for - each partition ends on a
cylinder, so its last head and sector say - or, blank, dimg's for its size. It
has the LBA calls, AH=41h-48h, unless `--no-lba` takes them away, so both of a
DOS's paths to a disk can be tried, and like the XT-IDE Universal BIOS it moves
at most 127 sectors a call.

The steps that follow run in order against everything written through INT
10h: wait for text, type, press a key, reboot. `--key` names the keys that are
not characters - Home, PgDn, Del, F1 to F10 and the rest - and Shift, Ctrl or
Alt with one, as the 5150's keyboard and BIOS give them: `ctrl+c` is ^C. A key
goes in once the console has been quiet for a moment, as a person types, so a
program that flushes the keyboard after its prompt still gets it. demu exits 0
when every step has happened and every key typed has been read, 1 when an
`--expect` timed out or keys were left unread, and 2 when the machine stopped -
as the 8086 model does at any instruction an 8088 does not have.

The BIOS is an XT's with an XT-IDE card's disks rather than the 5150's own to
the letter: INT 13h answers AH=08h and 15h for a floppy, and has no DMA
boundary error, no change line and no AH=17h or 18h. Like the real ones it
returns with interrupts on whatever the caller's flags, which keeps DOS's
clock ticking through its disk accesses. INT 14h and 17h, the serial and
printer BIOS, do nothing; there is no Ctrl+Alt+Del, so a test restarts with
`--reboot`; and the display is libdos's VGA in mode 3.
`--expect` sees only what goes through INT 10h: a program writing straight to
video memory shows on `--screen` but not to `--expect`.

## The debugger and the test suite

`demu.exe --test` runs the behavioural test suite and returns non-zero on
failure. The same binary is the debugger:

```powershell
.\exe\demu.exe --info GAME.EXE                  # MZ header, memory needed
.\exe\demu.exe --disasm GAME.EXE 40             # disassemble from the entry point
.\exe\demu.exe --run GAME.EXE --frames 400 --bmp shot.bmp
.\exe\demu.exe --run GAME.EXE --trace           # every DOS and BIOS call
.\exe\demu.exe --run GAME.EXE --trace-tail 200  # the last instructions executed
.\exe\demu.exe --run GAME.EXE --screen --state  # text screen, registers, memory
.\exe\demu.exe --run GAME.EXE --keys " `n" --key-delay 240 --bmp shot.bmp
.\exe\demu.exe --run GAME.EXE --wav sound.wav   # what came out of the speaker
.\exe\demu.exe --run .\GAME --args "dir" --screen  # mount a folder, use the shell
.\exe\demu.exe --bench GAME.EXE --seconds 3     # guest instructions a second
```

`--keys` types on the emulated keyboard as the program runs - letters, digits,
space, Enter and Esc - which is what gets a game past its title screen without
dui. To find out why a program does not work, in order:

1. `--trace` prints every DOS and BIOS call with its arguments and the address
   it came from. Nearly every failure shows here as a service returning
   something the program did not expect.
2. `--trace-tail n` prints the last `n` instructions executed, with registers:
   for a program that gives up without asking for anything.
3. `--bmp file` writes the final frame. The text-screen dump (`--screen`) is
   meaningless in a graphics mode; the bitmap is not.
4. `--state` prints registers, memory, open files and a disassembly window.

## dimg

```powershell
dimg -o <image> -b <bindir> [options]   # make a floppy, or a hard disk with -hd
dimg -dir <image>                       # list the volumes and the files on them
dimg -extract <image> <path> <file>     # copy a file out: C:\DOS\FORMAT.COM
```

makes a disk that boots the DOS in `<bindir>` - a 360 KB or 1.44 MB floppy,
or with `-hd` a hard disk behind FDISK's master boot record, C: then logical
drives up to Z: - laid out as DOS 4.0's FDISK and FORMAT lay one out, so that
FDISK, FORMAT and CHKDSK on the machine see what they made themselves. The
binaries are found in `<bindir>` whatever the case of their names. The image
is a sparse file, so a 32 GB card image takes the few megabytes written, and
dimg prints the DOSBox `imgmount` line that matches it. `-t` or
`SOURCE_DATE_EPOCH` fixes the dates and volume serial numbers, so a build
comes out the same every time. `dimg -h` lists every option. dos4z's boot
floppies and the CompactFlash card images for an IBM 5150 are made with it.

`-dir` and `-extract` read any FAT12 or FAT16 image, from dimg or not, and
letter a hard disk's partitions as DOS 4.0 does: the first primary partition
of a DOS type is C:, then each logical drive of one, formatted or not. A
partition DOS gives no letter is listed with no drive to extract from, a FAT32
one is listed as one it cannot read, and long file names are skipped. A
damaged image - a chain of clusters or partitions that loops - is reported
rather than followed.

dimg only makes new images: it cannot add a file to one, make a subdirectory,
or write into an image DOS has used. A hard disk always has 63 sectors a
track, so a card set up at another geometry needs partitions made by FDISK on
that machine.

## Building DOS programs

demu compiles C into a DOS `.COM` or small-model MZ `.EXE` with
[ddc](https://github.com/ZacWalk/ddc), which it embeds: most of C11 and much of
C23 - 32-bit `long`, 64-bit `long long`, structures assigned whole, function
pointers and varargs - with no floating point at run time and no structure
passed by value. [dos-programs.md](dos-programs.md) has demu's options, the
headers and C library, and the builtins, and ddc's
[docs/dos.md](https://github.com/ZacWalk/ddc/blob/main/docs/dos.md) what it
accepts for DOS.

```powershell
.\exe\demu.exe --cc .\examples\hello\hello.c               # writes hello.COM
.\exe\demu.exe --cc prog.c dos\lib\libc.c -I dos\include   # with the C library
.\exe\demu.exe --cc .\examples\xtree\xtree.c .\examples\xtree\dosio.c .\examples\xtree\tree.c .\examples\xtree\screen.c .\examples\xtree\ops.c --stack 3072 -o XTREE.EXE
```

`examples/xtree/` is a lightweight 8088 XTree tree-and-file manager built as a
small-model MZ `.EXE` (~39 KiB on disk, ~93 KiB RAM) for IBM PC 5150 hardware
and libdos.

`examples/shell/shell.c` is a DOS command interpreter built this way, following
COMMAND.COM's command set: a real DOS program that starts others through
INT 21h `EXEC`.

```powershell
.\exe\demu.exe --cc .\examples\shell\shell.c
copy .\examples\shell\shell.COM .\GAME\
.\exe\demu.exe --run .\GAME\SHELL.COM --args "dir" --screen
```

Like dui's prompt it runs no batch files and has no redirection or pipes. dui's
prompt is a separate, native one, there before any drive is mounted whether or
not you have built anything.
