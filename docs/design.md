# libdos design

How the emulator is put together and why, what it emulates, and what each
directory holds. Building it is in [building.md](building.md), using its tools
in [tools.md](tools.md), and building DOS programs with ddc in
[dos-programs.md](dos-programs.md).

## What it emulates

| Part | Coverage |
|------|----------|
| CPU | 8086 and 80186: every documented opcode and addressing mode, the segment wrap, BCD arithmetic, and string instructions that resume correctly after an interrupt; and the 80386's two-byte opcodes in their 16-bit forms. The 8086 models stop at anything an IBM PC's 8088 does not have |
| Memory | The full 1 MiB real-mode space with the MCB chain, PSP and environment block a program expects to walk; in boot mode as little as 32 KB of RAM, with nothing answering above it |
| VGA / EGA / CGA | 256 KiB of display memory with the graphics controller's four write modes, both read modes, latches, set/reset and bit mask; text modes, CGA 04h-06h, EGA 0Dh-10h, VGA 11h-13h; the 256-entry DAC and the EGA-compatible palette |
| Timer | 8253 channels 0 and 2. A game that reprograms channel 0 for a music tick gets IRQ 0 at that rate, not at 18.2 Hz |
| Interrupts | Two 8259s with real priority and masking, driving INT 8 and INT 9 through the vector table so a program can hook or chain them |
| Keyboard | 8042 controller with scancodes, the BIOS translation layer and the BIOS keyboard buffer, both reachable |
| Sound | AdLib / OPL2: nine channels, two operators each, four waveforms, envelopes, feedback and both connection modes. PC speaker driven from timer channel 2 |
| Mouse | INT 33h driver with position, buttons, ranges, motion counters and an on-screen pointer |
| DOS | INT 21h: console, handle-based file I/O with DOS's per-process handle tables and redirection, directory search, memory allocation, the DTA, interrupt vectors, dates and times, `EXEC` for child processes and overlays, COMMAND.COM /C carried out natively, and the MZ/COM loader with relocation |
| Disks | In boot mode only: INT 13h over disk images - two floppies, and two hard disks with CHS and the LBA calls - and INT 19h booting from them, on an IBM PC 5150's ROM |

### What it does not

- **32-bit code.** There are no 32-bit operands or addresses and no protected
  mode, so a DOS extender (DOS/4GW, CWSDPMI) will not run. Speed is not the
  limit: `demu --bench` measures tens of millions of guest instructions a
  second on a current PC.
- **A coprocessor.** The x87 escape opcodes consume their operands and do
  nothing, which suits a program that checks for one first.
- **Sound Blaster**, MIDI and the MPU-401: digital sound effects and speech are
  silent. The OPL's envelopes approximate the published rate tables, with no
  vibrato, tremolo or percussion mode, and the PC speaker plays no PWM samples.
- **VESA**, split screen and pixel panning. INT 10h AH=07h clears its window
  rather than scrolling it, and the retrace status on port 3DAh follows the
  cycle count, not a raster position.
- **Parts of DOS.** Of the FCB calls only AH=29h is there, to parse a file
  name, and it takes any drive letter A-Z. EXEC AL=01h is refused. There is no
  network redirector, SHARE or locking, and no Ctrl+C or Ctrl+Break: INT 23h
  and INT 1Bh are never raised and a ^C arrives as character 3. AH=59h always
  reports success, and AH=57h cannot set a file's date and time but says it
  has. The root of the drive lists `.` and `..`, and a far jump to FFFF:0000
  spins.
- **E0 scancodes and a joystick.** An extended key arrives with the numeric
  keypad's scancode, so a program reading raw scancodes cannot tell the two
  pads apart, and NumLock starts off. Port 201h reports no joystick.

## Shape

`src/emu/` is the emulator, behind a hard boundary from the hosts and the tools:
`machine`, the embeddable and non-copyable façade, owns exactly one
`machine_state`, the whole machine as plain data.

The library never opens a file. `host_services` (in `src/emu/host.h`) is the
only way out: a host implements it and decides what `C:\` means. That is what
makes the emulator embeddable and what stops a program reaching outside its
folder. Boot mode adds one more door of the same kind: the disks are
`block_device`s (`src/emu/block-device.h`) that a host attaches, and where
their sectors live is again the host's business.

### What each directory holds

| Path | Contents |
|------|----------|
| `src/emu/` | The emulator, platform independent. Builds `libdos`. |
| `src/disk/` | Bootable DOS disk images - FAT12 floppies and partitioned FAT12/FAT16 hard disks - and the reader that finds the files on one again, platform independent. Builds `libdos_disk`. |
| `src/host/` | The host interface over a folder: one directory presented as the emulated drive, as DOS names and finds what is in it. Standard C++ but for `host-win32.cpp` and `host-posix.cpp`. Shared by demu and dui. Builds `libdos_host`. |
| `apps/dui/` | dui, a `ui::shell` over libdesktop's `core`, `platform`, `render` and `ui` libraries: window, drawn menu, keys, the screen's surface element and sound, its frames stepped by the shell's loop, and the agent mode libdesktop's shell serves from it. |
| `apps/demu/` | demu: the test suite, the debugger, `--cc`, which compiles C for DOS with ddc, the program runner (`runner.cpp`, with LIB's stand-in in `lib-omf.c` and the system's terminal in `terminal-win32.cpp` or `terminal-posix.cpp`), and boot mode's headless runner (`boot.cpp`). |
| `apps/dimg/` | dimg, the command line for `src/disk/`: the files, the sparse image file and the options. |
| `dos/` | The 16-bit DOS C SDK: headers in `dos/include` and the C library `dos/lib/libc.c`. |
| `examples/` | 16-bit DOS C programs compiled by ddc: `hello/` (`hello.c`), `shell/` (`dos.h` and `shell.c`), `xtree/` (a lightweight 8088 XTree file manager built as a small-model MZ `.EXE`) and `bench/` (`bench.c` and `roundtrip.c`). |
| `tools/` | `make-font.ps1`, which regenerates the character generator in `src/emu/rom-font.cpp`, `ddc-fingerprint.ps1`, which pins what ddc makes of libdos's DOS programs, `generate_icon.py`, which regenerates dui's icons, and `test_mcp_session.py`, which tests dui's MCP tools headlessly. |
| `docs/` | This document, [building.md](building.md), [tools.md](tools.md), [mcp.md](mcp.md) and [dos-programs.md](dos-programs.md). |

## Mapping, not emulating

There is no DOS in memory. `dos.cpp` implements the *interface* DOS presents -
INT 21h, the PSP, the MCB chain, the environment block - and hands file work to
the host. This is the same trade Wine makes: you get a program's behaviour
without a copy of the operating system, and you lose anything that depends on
DOS internals rather than its documented interface.

The line is drawn at what programs can observe:

- Things programs read directly are held in **emulated memory**, not C++
  fields: the MCB chain, the PSP, the BIOS data area, the keyboard buffer, the
  timer tick at `0040:006C`. A program that walks the MCB chain finds a real
  one.
- Things only reachable through a documented call are held in C++ (the file
  handle table, the search contexts).

### Boot mode

The one exception, for testing a DOS rather than running programs on one.
`power_on` sets `machine_state::boot_mode`, and a reset then builds an IBM PC
5150 instead: the BIOS's vectors up to INT 1Fh and nothing above them, the
ROM's model byte (`FF`) and date, the diskette parameter table at `F000:EFC7`,
and the reset vector at `F000:FFF0` holding a callback that powers the machine
off and on - which is where FDISK's restart, a far jump to `FFFF:0000`, lands.
`dos_reset` is not run and `machine_callback` never reaches `dos_interrupt`:
the DOS on the disk installs its own INT 21h, and a vector it has not set is
zero, as on the real machine.

The BIOS is libdos's own and stays high-level. INT 13h serves drives a host
attaches as `block_device`s - two floppies, as an XT has them, and two hard
disks as an XT-IDE card's BIOS presents them: CHS with up to 256 heads, plus
the LBA calls when the drive is given them, 127 sectors at most a call as EDD
and the XT-IDE Universal BIOS allow - and INT 19h reads the boot drive's first
sector to `0000:7C00` and jumps to it. Like the real ones, INT 13h returns with
interrupts on whatever the caller's flags were. Nothing is timed: a sector
arrives the moment it is asked for, so a whole FORMAT runs in a second. A host
that wants to watch the console has `video_text`, every character through INT
10h in order, which is what demu's `--expect` reads. The power-on callback is
only answered in boot mode: a program under the mapped DOS that runs into it
does not get a machine without its DOS.

## The callback opcode

Every interrupt vector the emulator services points at a stub in a reserved
page at `F000:E000`. A stub is three bytes: the callback opcode `F1`, the
vector number, and `IRET`. When the CPU meets `F1` it calls
`machine_callback`, which dispatches to the DOS or BIOS layer, and then the
`IRET` returns to the program.

Trapping at the *vector* rather than at the `INT` instruction is the point:

- A program can read the vector with AH=35h, keep it, install its own handler,
  and chain to ours. That works because "ours" is a real address holding real
  instructions.
- A program can take a vector over completely and never reach us, as it
  should.
- The INT 8 stub is longer, because the BIOS timer handler is: it updates the
  tick count, chains to INT 1Ch with a real `CD 1C`, and only then
  acknowledges the interrupt.

A service that has to return a status in the flags - most of INT 21h - calls
`cpu_set_iret_flag`, which rewrites the flags word the `IRET` will pop.

A service that has to *block*, such as INT 16h AH=00h with no key waiting,
rewinds the return address by the two bytes of the `INT` instruction and
returns. The program asks again on its next instruction, and the machine keeps
running in the meantime. Nothing in the emulator ever waits.

## Execution model

Everything is driven from `cpu_step(machine_state&)`, which executes one
instruction and returns the cycles it cost. `machine::exec(budget)` loops until
the budget is spent, advancing the timer by exactly the cycles used, then
renders one frame.

`cpu_step` executes **one repetition** of a string instruction, so an interrupt
can land in the middle of a `REP` as it does on hardware. When that happens the
return address is rewound to the first byte of the instruction, prefixes
included, so the `IRET` resumes the block move with whatever `CX` is left.
Getting this wrong does not crash anything - it silently truncates block moves,
which is how it shows up as "packed file is corrupt" in a self-extracting
executable.

There is no scheduler and no event queue. Chips see time only at instruction
boundaries; in exchange the whole machine is one function call with no
allocation.

## Memory

`mem_read8` / `mem_write8` are the only path to memory. Both are a range test:
`A0000-BFFFF` belongs to the display adapter, `C0000` and above is ROM, and
everything else is the flat 1 MiB array. Addresses are masked to 20 bits, so a
segment:offset pair at the top of memory wraps the way an 8086 without an A20
gate does.

## CPU

`src/emu/cpu.cpp` is a switch-per-opcode interpreter over `machine_state::cpu`,
derived from Andrew Jenner's reenigne 8086 core and extended with the 80186
instructions late-80s games assume: `PUSHA`/`POPA`, `PUSH imm`, `IMUL imm`,
`ENTER`/`LEAVE`, `INS`/`OUTS`, `BOUND`, and shifts by an immediate count (with
the 186's 5-bit count mask).

The 80386's two-byte opcodes are there too, in their 16-bit forms, because a
16-bit program built for a 386 is full of them: near `Jcc`, `SETcc`,
`MOVZX`/`MOVSX`, `BT`/`BTS`/`BTR`/`BTC`, `BSF`/`BSR`, `SHLD`/`SHRD`,
`IMUL r,rm`, `FS` and `GS` with their overrides, and `LSS`/`LFS`/`LGS`. What is
not there is the other half of a 386 - 32-bit operands and addresses, and
protected mode - so the register file is still 16 bits wide.

State that must survive between `cpu_step` calls - the opcode, the REP mode,
the segment override, the instruction's first byte - lives in `cpu_state`.
Everything else is a per-instruction `x86` struct built on the stack.

Cycle counts are approximate - a base cost per opcode class plus the effective
address and branch penalties - good enough to pace the timer and the retrace
status, and claimed to be no more.

### Processor models

`machine::set_cpu_model` picks what the interpreter is, and `machine_reset`
keeps it. The default, `i386`, is everything above. `i80186` drops the 386's
two-byte opcodes. The two 8086 models are for software that has to run on an
IBM PC: they **stop the machine** - `machine_fault`, with the opcode and its
CS:IP in `error()` - at any instruction an 8088 does not have, rather than
running it, because a program quietly relying on a newer chip is exactly what
testing on one is meant to catch. Where an 8086 behaves differently they behave
like one: `PUSH SP` pushes the decremented value, a shift by CL uses all of CL
rather than CL mod 32, and segment register fields 4-7 repeat ES-DS. They also
stop at an encoding that means nothing, where the default only notes it.
`i8086_strict` additionally refuses the instructions an XT with no coprocessor
has no business executing - x87 escapes, `WAIT`, `LOCK` and `HLT` - which is
what demu runs the original 1988 build tools under.

## Video

`vga_state` holds 256 KiB of display memory **plane-interleaved**: byte
`offset` of plane `p` is at `mem[offset * 4 + p]`. That one decision makes all
three addressing modes cheap:

- **chain 4** (mode 13h): the CPU address *is* the array index, so the
  256-colour modes are a plain linear array.
- **odd/even** (text and CGA): address bit 0 picks the plane.
- **planar** (EGA and VGA 16-colour): the address selects one offset across all
  four planes, gated by the map mask, the bit mask, the latches, set/reset and
  the ALU function. All four write modes and both read modes are implemented,
  because EGA games use every one of them.

`vga_render` turns whatever the mode is into a 32-bit frame buffer at the
mode's **native resolution**. The library never scales; the host does, and dui
only by a whole number on each axis - a fractional factor has to drop or
double individual rows, which is exactly what makes an emulated screen look
uneven.

The character generator is a 256 x 32-byte table seeded from `rom-font.cpp`
and replaceable through INT 10h AX=1100h, so a program that uploads its own
font gets it. The font itself is 8x8: codes 0-127 are the IBM PC BIOS glyphs
and the line-drawing and shading sets above 127 are generated from the edges
each character reaches, since geometry beats a traced bitmap. Text modes are
therefore 8x8 cells - 640x200 for 80x25 - rather than the VGA's 8x16, which
keeps every glyph pixel square once the host has scaled it. Of the upper half
of code page 437 only the shading, block and line-drawing characters are
drawn, with A0h-A5h borrowing their unaccented letters; the other codes above
127 are blank.

`exec` calls `vga_render` at the point in the budget where the emulated
vertical retrace falls, not at the end. A game that waits for retrace before
drawing has finished by then, so what the host presents is a whole frame
rather than a half-drawn one. The retrace period is the VGA's ~70 Hz while a
host asks for 60 frames a second, so a budget can span two of them; `exec`
samples at the *last* retrace inside the budget, because taking the first
leaves the picture ageing by a varying fraction of a frame and that reads as
judder. dui composes the scaled picture into one surface, which a libdesktop
surface element keeps in a texture, updated in place each frame and drawn
point-sampled on black, so every repaint - a paused or uncovered window's
too - shows a whole frame.

Colour goes attribute → attribute palette register → DAC. The DAC default
depends on the mode, and this matters: a VGA in a 16-colour or text mode loads
the 64 EGA colours indexed by the `rgbRGB` value in an attribute palette
register, while mode 13h loads the 256-colour ramp. Rendering an EGA game
through the 256-colour palette produces a picture that is recognisable but
completely the wrong colours.

## Timer and interrupts

`pit_step` converts CPU cycles into 1.193182 MHz ticks with a fractional
remainder, so no time is lost, and counts each channel down. Channel 0 raising
IRQ 0 at whatever rate the program programmed is the whole point: DOS games
reprogram it for music and animation, and hard-coding 18.2 Hz makes them run at
the wrong speed.

The counters are not moved on after every instruction, though, because that
is a large share of the interpreter's time. `exec` adds each instruction's
cycles to `pit.pending` and calls `pit_sync` only when they reach `pit.due`,
the number of cycles until channel 0 next reaches zero. That raises IRQ 0 on
exactly the instruction stepping every time would, because stepping is
additive; and since the counters are otherwise stale, anything that looks at
them - a read or write of the timer's ports, or a change to channel 2's gate
through port 61h - calls `pit_sync` first.

The two 8259s model interrupt request, in-service and mask registers with real
priority. `cpu_step` takes a pending interrupt at an instruction boundary when
IF is set and a request is outstanding, and the vector goes through the IVT
like any other - so if a program hooked INT 8, its handler runs.

## Sound

`sound.cpp` is a YM3812 (OPL2): nine channels of two operators, four waveforms,
an envelope generator, feedback and both FM and additive connection, plus the
PC speaker driven from timer channel 2.

Register writes are **timestamped** with the machine's cycle counter and pushed
onto a queue. `sound_render` replays them against the sample clock. That is
what lets a host run a whole frame of emulation and only then ask for its
audio, without every note change snapping to a frame boundary.

The one exception is the AdLib detection sequence, which writes the timer
control register and reads the status back immediately; that path is tracked
outside the queue so it can answer at once.

Whether audio is on is the host's setting, not the machine's, so `machine_reset`
preserves it alongside the host pointer and the clock speed. It has to: the
shell resets the machine to start a program, and losing the flag there silences
everything the user actually runs.

## Command interpreter

`shell.cpp` is a small command prompt that owns the machine when no program is
running. It is deliberately **not** a DOS program: there is nowhere to load one
from before a drive is mounted, and a native one can start the first program
without an `EXEC` implementation. It writes through `vga_write_char` and reads
through `bios_pop_key`, so it behaves like a program on the machine, and it
reaches the drive through the same `host_services` calls INT 21h uses - what
`DIR` lists is exactly what a program will find.

While the shell is at its prompt `exec` does not step the CPU at all; there is
no program to run, so it only ticks the clock for the cursor blink. Starting a
program resets the machine and loads it, keeping only the current directory;
when the program terminates, `exec` sees `exited` and hands control back to the
prompt instead of ending the session.

Its built-in commands are not its own: `command.cpp` has them - COPY, DEL,
REN, TYPE, ECHO, CD, MD, RD, SET, PATH, ATTRIB, DIR, CLS, VER and the rest of
COMMAND.COM's - writing through a `command_output` the caller supplies. The
prompt's writes to the screen; the other caller's goes through a program's
standard handles, which is the next section. A command's question - DEL's
"Are you sure (Y/N)?" before it empties a directory - goes through it too:
COMMAND.COM /C reads the answer from standard input, and the prompt, which
cannot stop to wait, keeps the question open and takes the next line typed
as the answer.

## COMMAND.COM, mapped

A program that needs a shell - NMAKE does, for every command line that is not
a plain program - EXECs COMMAND.COM with `/C` and the line. There is no
COMMAND.COM to run, so `exec` hands the line to `command_exec`, which carries
it out for the caller: a built-in command runs at once, with the caller's own
handles 0 and 1 pointed at any `<`, `>` or `>>` file for as long as it takes;
a program is found the way COMMAND.COM finds one - in the current directory,
then along PATH from the environment the caller passed, `.COM` before `.EXE` -
and started as the caller's own child through `dos_start_child`, with the
redirections given to the child's handles instead. The return code of either
is what AH=4Dh then reports, and IF, FOR and CALL take the rest of their line
as a command of their own. Pipes and batch files are refused rather than
pretended.

A host can stand in for a program too. `host_services::run_native` is asked
first on every EXEC, by the program's name; demu answers for LIB, whose real
executable is an OS/2 bound one that cannot run here. Its stand-in takes each
file name the way DOS would - from the directory LIB was started in, on drive
C: - so it reaches nothing outside demu's root, and it exits 1, as LIB does,
when a file cannot be read or written or a table overflows.

## Files and handles

DOS's own shape, because programs depend on it: a **system file table** of
open files and devices (`dos_state::files`, each with a reference count), and
in every PSP a **handle table** - 20 bytes at PSP:18h, or a bigger one AH=67h
moves elsewhere - whose entries index it. A child inherits its parent's handles
(those not opened with the no-inherit bit), so redirection set up by a parent
reaches the child; AH=45h and AH=46h make a second handle on the same entry, so
the two share a position; and a process that ends has its handles closed for
it. The standard handles start as CON, AUX and PRN, and CON, NUL, AUX, PRN,
COMn and LPTn are devices by name in any directory, as DOS reserves them.

The console is where the host says it is. By default CON reads the emulated
keyboard and writes the screen; a host that overrides `console_write` and
`console_read` - demu - takes it over, and `console_is_device` decides what
AH=4400h reports, which is how a C runtime knows its output is a file. The
character functions (AH=01h-0Ch) go through handles 0 and 1, so they follow a
redirection too.

Names are cut to 8.3 where DOS cuts them - the last component of a file a
program creates, opens, renames or deletes - so LINK's `ramdrive.map -map` is
RAMDRIVE.MAP. A directory search's state lives in the program's DTA, with a
stamp that tells a search DOS has since closed from its successor: a program
that only wants to know whether a file exists never finishes a search, so one
for a single name is closed at once, and of the rest the one stepped longest
ago makes way - never one a program is still walking.

The input status calls - AH=0Bh, AH=06h with DL=FFh and AX=4406h - say what
DOS says: a redirected file has a character until its end, the emulated
keyboard when a key is waiting. A host that has the console answers for it
through `console_ready`, without waiting: demu says yes for a key pressed at
the terminal, or for bytes still to come when its own standard input is a
file or a pipe.

## The folder host

`src/host/folder-host.cpp` is the `host_services` demu and dui use: one folder
of the host's is the drive, and nothing outside it can be reached - a path that
would climb above the root is refused rather than clamped. It is standard C++;
what the C++ library has no word for is behind `src/host/host-os.h`, in
`host-win32.cpp` or `host-posix.cpp`: files opened as DOS without SHARE opens
them, the attributes beyond the directory bit and local time. What DOS sees of
the folder is what Windows shows a DOS program of one, and `test_folder_host`
in the demu suite pins it on both systems:

- **Names.** An entry whose name DOS can use - eight characters, a dot and
  three - is known by it in upper case, whatever case the host spells it in;
  a longer one by an alias made as Windows makes them: the first six
  characters DOS can use, `~` and a number, and three of the extension, so
  `longfilename.text` is `LONGFI~1.TEX`. The aliases are numbered in the
  order the folder is listed, so they are the same each time it is read, but
  they are the host's own: a short name a Windows volume keeps is not used.
  Of two host names that differ only in case, the first in that order keeps
  the DOS name and the other gets an alias. A path finds each name by its DOS
  name, its alias or its long name, whatever the case - on Linux
  `C:\GAME\WL.EXE` is `game/wl.exe` - and a name that is not there is made as
  it was spelt. A name loses the dots and spaces it ends in, as Windows reads
  one: `FILE.` is `FILE`.
- **Searches** match as FindFirstFile matches: `*.*` is everything, `?` is one
  character or none before a dot or at the end, `*.` the names with no
  extension, and a pattern matches the long name as well as the DOS one. A
  directory is listed in the order Windows lists one, by name ignoring case,
  after `.` and `..` - which the root of the drive lists too, as any folder
  but the root of a file system does. Hidden and system files are listed
  whatever the search asks for.
- **Attributes.** Windows keeps all four of read-only, hidden, system and
  archive. On Linux a file's read-only is its write permission, and the rest
  are kept in the `user.DOSATTRIB` extended attribute, in the form Wine and
  Samba keep them, where the file system takes one; where it does not,
  setting them fails as access denied. A directory's read-only is kept there
  too, since a directory without write permission would take no new files,
  and a read-only one on Windows does. A file nobody has set attributes on is
  marked for archiving, as Windows marks a new one, and a file written
  through the host is marked again. A copy has the date and attributes of
  what it copied. A read-only file is neither deleted, made again nor copied
  over, and asked for with write access it is opened to read - whoever runs
  the host, root included - and a read-only directory is not removed.
- **Files** can be open any number of times, and one another handle has open
  can be deleted or renamed. Nothing is renamed over a file that is there.
- **Dates** are the local time of the last write; one outside 1980 to 2107 is
  none.

## Running another program

INT 21h AH=4Bh is where the mapping approach earns its keep and where it is
most delicate. The handler puts the parent's CPU state aside, loads the child
into free memory and leaves the CPU at the child's entry point.

Two details make it work:

- The parent is saved with the `INT`'s own return frame already unwound - the
  IP, CS and flags the `IRET` would have popped are read off the parent's stack
  and folded into the saved state, with CF cleared. When the child ends, the
  parent resumes at the instruction after its own call with DOS's success
  answer already in place.
- Changing CS:IP inside a callback means the `IRET` at the end of the stub is
  never reached, because the CPU fetches its next instruction from wherever the
  callback left it. That is what lets a service jump somewhere else entirely
  rather than return.

A process ends through `terminate`, which closes its handles, puts back the
INT 22h, 23h and 24h vectors its PSP saved when it started, frees every memory
block it owned - that is what the owner field in each MCB is for - and pops the
parent back. Only when there is no parent left does the machine stop, its
memory free again for the prompt or the next program.

A child gets its own copy of the environment - the block the parent passed, or
the parent's own - with a count of 1 and its full path after it, which is where
a C runtime finds `argv[0]`; and PSP:0002 is the end of the block it was given,
which is what a C runtime sizes its data segment and heap from. AL=03h loads an
overlay at a segment the caller owns, relocated by the factor it gives.

## Disk images

`src/disk/` makes the disks a real DOS boots from, which is a different job from
the emulator's: there, a folder is the drive; here, the drive is FAT on
sectors. It takes the boot code and the files' bytes and writes through a
`disk_sink`, which is told the image's size first and then gets only the
sectors that hold something - so dimg's sink is a sparse file and a 32 GB card
image costs the few megabytes written, and the suite's is a map of sectors.

The layout is DOS 4.0's own, so that FDISK, FORMAT, CHKDSK and SYS on the
machine find what they would have made. A hard disk has 63 sectors a track and
16 heads up to 504 MB, 255 above; a partition starts a track into its
cylinder - the first sector holds its partition table, FDISK's MBR for C: or an
EBR for a logical drive - and ends on a cylinder; the types are FDISK's (01h up
to 32680 sectors, 04h to 32 MB, 06h beyond, or 0Eh and 0Fh with LBA). Each
volume gets the cluster size IO.SYS's DiskTable2 gives one of its size, and a
FAT the size FORMAT gives it. That FAT is an entry or two short of the clusters
on some sizes - FORMAT's formula, like IO.SYS's, leaves out the two entries
before the first cluster - so a file is never put in a cluster with no entry;
DOS reads such a cluster's entry from the second FAT's media word and so never
uses it either. Files are never deleted from an
image being built, so each one is contiguous, which IO.SYS has to be. The date
and serial number come from the caller in a `disk_stamp`, so a build that fixes
them gets the same image every time.

The reader goes the other way and assumes nothing it made: it takes the
parameter block's word for the layout, finds the logical drives by walking the
EBR chain - only forward - letters them as DOS 4.0 does, tells FAT12 from FAT16
by the cluster count as DOS does, and gives up on a chain of clusters that
leaves the volume or loops, listing a directory several entries share once.

## Introspection

`debug_capture` fills a `debug_state` with the CPU, video, DOS and timer state
plus a disassembly window. It is strictly side-effect free: it reads emulated
memory directly rather than through the bus, so looking at a machine can never
acknowledge an interrupt out from under a program.

The disassembler in `debug.cpp` is demu's: `--disasm`, the window `--state`
prints, and the ring of the last instructions executed that `--trace-tail`
keeps.

## Rules that keep this working

1. `mem_read8`/`mem_write8` are the only path to memory, and `host_services` -
   with, in boot mode, the `block_device`s a host attaches - the only path to
   the outside world.
2. Nothing in the emulator blocks. A service that cannot answer yet rewinds the
   caller and returns.
3. State a program can observe lives in emulated memory, not in C++ fields.

The directory boundaries `src/emu/` sits inside, and the tests that are its
contract, are in [AGENTS.md](../AGENTS.md).
