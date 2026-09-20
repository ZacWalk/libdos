# libdos design

libdos is a PC that runs DOS programs, in C17: an emulated machine whose DOS is written in C rather than loaded from a
disk, and three tools on it - demu at a terminal, dimg for disk images and dui in a window. It follows dd's
[C rules](../../dd/docs/c.md), [memory](../../dd/docs/memory.md) and [threads](../../dd/docs/threads.md), puts
[dd.h](../../dd/docs/dd-h.md)'s types at its interfaces, builds dui as an [application](../../dd/docs/apps.md) on
libdesktop and tests as [testing](../../dd/docs/testing.md) says. This file holds what is particular to libdos: who owns
a machine and what it hands back, where it runs, and what it promises to be.

A machine runs in one of two modes. In **program mode**, the default, nothing of DOS is in emulated memory: the machine
loads a program or starts its shell, each DOS and BIOS call is answered in C, and files come from a *host*, a table of
functions the embedder fills. In **boot mode** the machine is an IBM PC with disk drives: it boots the DOS a disk image
holds, and C answers only the BIOS.

## The parts

| Part | Target | What it owns |
| --- | --- | --- |
| `src/base` | `libdos::base` | The checks, views and text the libraries share, in the internal `dos-base.h` |
| `src/emu` | `libdos::libdos` | The machine: processor, chips, display, sound, BIOS, mapped DOS, shell, debugger |
| `src/disk` | `libdos::disk` | Bootable floppy and hard-disk images, made and read in memory |
| `src/host` | `libdos::folder_host` | A host that serves a folder as drive C, through libdesktop's `sys` |
| `apps/demu` | `demu` | A program run at the terminal, disk images booted, C compiled to DOS by ddc |
| `apps/dimg` | `dimg` | Disk images made as sparse files, listed, and files copied out of them |
| `apps/dui` | `dui`, `dui_core` | The machine in a window on libdesktop's platform and views, and its agent session |
| `dos/` | | The headers and the C library DOS programs are compiled against |
| `examples/` | `libdos_embed_example` | A host in one file, small DOS programs, the compiler benchmark and XTree |
| `tests/` | `libdos_tests`, `libdos_folder_host_tests`, `dui_tests` | The suites, and the DOS programs they run |

The public headers are in `include/libdos/`: `machine.h` is the instance, `host.h` the tables a machine asks the system
through, `debug.h` the disassembler and the register snapshot, `disk-image.h` the disk images and `folder-host.h` the
folder host. The machine's library knows no file, window, clock or thread. The folder host is the one library that
reaches the system, and its header names nothing of `sys`'s, so including it pulls nothing across.

## Data

- **A machine is one block.** `dos_machine_size` gives its size for a config, `dos_machine_init` makes it in the
  caller's block (`DD_TOO_SMALL` when that is short) and `dos_machine_create` in one from the caller's allocator. The
  block holds the guest's 1 MiB of addressable memory and 64 KiB more exposed only through the host's raw memory API
  (`DOS_ADDRESS_SPACE` is their total), the display adapter's planes and picture, the processor, chips, BIOS and DOS
  tables and the shell. `dos_machine_close` lets go of what the machine holds of its host - open files, searches, the
  host and the drives - and may be called again;
  `dos_machine_destroy` gives the block back.
- **Scratch** is the config's `scratch_size` bytes at the end of the block: the image EXEC reads, the names a wildcard
  command collects, COPY's buffer. With the config's `alloc` it grows past that a piece at a time, each piece given
  back before the call that took it returns; without one, what does not fit fails as DOS fails for want of memory.
  Every use restores the arena to the mark it started from.
- **What a machine borrows**: the host and drive tables are copied, and their `ctx` must outlive the machine or stay
  live until detached; the allocator is kept, and must outlive it too. A program image given to
  `dos_machine_load_program` or `dos_machine_run_image` is copied in and need only last the call.
- **What it hands back**: `dos_machine_framebuffer` and `dos_machine_picture` - 0x00RRGGBB words, `DD_PIXEL_BGRX8`, at
  most 720x480 - are valid until the next `dos_machine_exec`; `dos_machine_error` as long as the machine. The text
  screen, memory and sound go into the caller's buffers, and `dos_machine_text_screen` answers `DD_TOO_SMALL` with the
  size it needs.
- **Untrusted bytes** - an MZ header, an overlay, a boot sector, a disk image's tables - are read through
  `dd_reader`, as [memory's safety rules](../../dd/docs/memory.md#safety-rules) require.
- **A folder host is one block** too, made by `_init` or `_create`. Its config's `alloc` holds a folder's listing and an
  open search, a piece at a time, and must outlive the host; the host must outlive every machine given its table.
- **The disk library opens no file.** A floppy is built in the caller's memory, a hard disk is written through a
  `dd_file_writer` and an image is read through a `dd_file_reader`. A report, a volume list and a listing are packed
  blocks, placed by the caller's `dd_pack` in its buffer or from its allocator and freed with `dd_block_free`; each has
  a magic (`DKRP`, `DKVL`, `DKLS`) and a version, and its accessors check what they return lies inside the block. A
  file's bytes go to the caller's memory, with the `DD_TOO_SMALL` protocol. Scratch is the caller's arena, restored
  before each call returns.
- **The applications** allocate through one allocator each: demu and dimg through `sys_heap_allocator()`, dui through
  `apps/dui/heap.c`, the C runtime's `malloc` with counts kept, which the agent session reports. `heap.c` is the one
  `malloc` the `alloc-sites` test allows. dui keeps one static `dui_app`, and the machine and the folder host it makes
  share its allocator.

## Threads

- **The libraries make no thread and take no lock.** A machine is used by one thread at a time, and so is a folder
  host; a host's entries are called on the thread running the machine, during the call into it. A folder host given to
  two machines ties them to one thread.
- **demu and dimg run on one thread.** On Linux and macOS, demu's signal handlers put the terminal back on a signal that
  ends the process and around `SIGTSTP` and `SIGCONT`, then let the signal act as it would have; what they share with
  the program is `volatile sig_atomic_t`.
- **dui runs on libdesktop's loop thread**: the machine, the folder host, the views' callbacks and the agent tools. A
  step of the run (`app_step`) feeds the machine the agent's queued input, runs `dos_machine_exec` for a sixtieth of a
  second's cycles, gives that frame's sound to the stream and shows the picture.
- **The sound device's clock paces dui.** Without sound the run steps 60 times a second. With it the run steps 240
  times a second and a step runs a frame only when the stream has room for the frame's 735 samples, so the stream
  neither runs dry nor overflows as the wall clock drifts from the device's. A stream that refuses a frame is closed and
  the run goes back to 60 steps, silent. Paused, nothing runs; a system going to sleep stops the sound, and waking
  starts it again.
- **What crosses to the loop is posted.** A file dialog answers by post with a token and the screen view's generation,
  and an answer for an older showing is dropped ([currency](../../dd/docs/threads.md#currency)).
- **The picture is double-buffered**: the texture borrows the buffer shown while the next frame is copied into the
  other, and a frame the same as the last draws nothing.
- **Agent tools never block the loop.** `dos_open`, `dos_type`, `dos_wait` and `dos_mouse` can wait for the screen:
  such a call holds one of 16 wait records by key - its index and generation - and is answered at a later step through
  `ui_agent_call_answer_when`. A cancelled call is never answered, so its record is taken again five seconds after its
  wait would have run out; a call answered later than that finds its key stale and leaves the record alone. A reset
  or a mount ends every call waiting, which answers at once that its condition was not met. The
  agent's keys (up to 4096) and mouse events (up to 64) are queued and reach the machine a frame apart; a person's keys
  go to it at once.
- **`heap.c` counts with `sys` atomics**: the platform calls the allocator from the loop, from `sys`'s pool while a
  frame is drawn and from the threads that post.

## What it emulates

The contract is the behaviour programs depend on, not the hardware's every edge: what is not modelled is either absent
to the program, as a missing card is, or stops the machine with the reason in `dos_machine_error`.

| Part | What a program finds |
| --- | --- |
| Processor | An 8086, 80186 or the 386 model, interpreted; see below |
| Memory | 640 KB of RAM, the display window at A0000-BFFFF, read-only ROM above C0000, addresses wrapping at 1 MiB |
| Timer | An 8253 at 1193182 Hz: channel 0 is IRQ 0, 18.2 times a second until reprogrammed; channel 2, the speaker. Modes 0 and 1 signal once a count; the others repeat |
| Interrupts | Two 8259s, the slave cascaded through the master's IRQ 2 (a request raised on IRQ 2 lands on IRQ 9, as on an AT), with only the timer and the keyboard unmasked, as the BIOS leaves them |
| Keyboard | An 8042 giving XT scancodes (set 1); port 61h's refresh bit toggles with the cycle count |
| Display | A VGA with the BIOS modes below, latches, the write modes, colour compare and retrace from the cycle count |
| Sound | An AdLib (OPL2) and the PC speaker |
| Mouse | A driver on INT 33h, version 8.00, drawing its own arrow |

- **The processor** is an 8086/80186 interpreter with the 80386's two-byte (0Fh) opcodes in their 16-bit forms and the
  FS and GS prefixes. The 386 model, the default, is what late-80s programs assume; it has no 32-bit operand or address
  prefix and no protected mode. A model without an opcode stops the machine with `DD_UNSUPPORTED`: the 80186 lacks 0Fh
  and 64h-67h, and the 8086 also 60h-6Fh, C0h, C1h, C8h and C9h. The strict 8086 also refuses WAIT, the x87 escapes,
  LOCK and HLT, which a program on an XT without a coprocessor has no business executing. The 8086 models behave as an
  8088 where it differs - PUSH SP, unmasked shift counts, segment fields 4-7, MOV CS and the register forms of POP and
  MOV immediate's unused fields - and stop at an encoding that means nothing (`DD_MALFORMED`); the others record it in
  `dos_machine_error`, do nothing for it and carry on. An encoding that means nothing on any model - LEA, LES, LDS or
  BOUND of a register, a far CALL or JMP through one, FEh's fields 2-7, a segment field past the model's registers -
  changes no register and transfers no control. BOUND's fault (INT 5) returns to the BOUND, as an 80186 does.
- **Time** is counted in cycles the interpreter estimates - a base cost an instruction, more for memory operands, taken
  jumps, multiplication, division and shifts - not from an 8088's timing tables. `dos_machine_set_cpu_hz` (8 MHz at
  power-on) sets how many make a sixtieth of a second and how fast the timer counts against them.
- **Interrupts** are taken between instructions, never inside a prefix, and only with IF set. One may land in the
  middle of a REP, which then resumes from its prefix with what CX is left. None is taken after an STI that sets IF,
  or after a load of SS - or, on the 8086 models, of any segment register - until the next instruction has run; TF
  waits for the same instruction. With TF set, INT 1 follows each instruction but an INT, a fault or a prefix; a REP
  traps after each repetition and resumes from its prefix.
- **Memory** has one path, `dos_mem_read8` and `dos_mem_write8` in `machine-state.h`, which masks the address to 20
  bits for guest accesses. Port 92h reports A20 enabled, but it does not change that wrapping. A booted machine with
  less than 640 KB reads FFh above its RAM, and writes there are lost.
- **The display modes:**

| Modes | Picture | What it is |
| --- | --- | --- |
| 00h, 01h | 320x200 | 40-column text |
| 02h, 03h, 07h | 640x200 | 80x25 text in 8-line cells |
| 04h, 05h | 320x200 | CGA, 4 colours |
| 06h | 640x200 | CGA, 2 colours |
| 0Dh, 0Eh | 320x200, 640x200 | EGA planar |
| 0Fh, 10h | 640x350 | EGA planar, 14-line cells |
| 11h, 12h | 640x480 | VGA planar, 30 rows |
| 13h | 320x200 | 256 colours, chain-4, with the VGA's default palette |

  Power-on is mode 03h at 720x400 in 16-line cells; setting a mode with bit 7 set keeps memory. A mode the adapter does
  not have leaves the adapter unchanged but remembers the number, so a program probing for an SVGA mode does not blank
  the screen, and the VESA calls (AH=4Fh) answer that they failed. Text is drawn from the character generator, which
  reset loads with the 8x8 font in `rom-font.c`, stretched to taller cells.
- **Sound**: the OPL2's 9 channels and 18 operators, with its waveforms, feedback, envelopes and the timers programs
  detect it by; tremolo, vibrato and the rhythm mode are not modelled. Register writes are stamped with the cycle count
  and replayed against the sample clock, so a host can run a whole frame and then ask for its audio without moving note
  changes to the frame's edge. `dos_machine_generate_audio` makes mono samples at 44100 Hz for the time since its last
  call; it is silent until `dos_machine_set_audio_enabled`.
- **Not there**: a joystick (port 201h answers F0h), a Sound Blaster, extended memory (INT 15h AH=88h answers 0), a
  clock chip in boot mode, and a coprocessor - the models other than the strict 8086 skip an x87 instruction, and a
  program that needs one checks for it first. INT 33h function 0Ch keeps the handler for function 14h to report back,
  but never calls it. INT 23h and 1Bh are never raised.

## DOS, mapped rather than run

- **There is no DOS kernel in emulated memory.** Each vector the machine services points at a stub in the F000:E000
  page - the opcode F1h, the vector, then IRET - so a program can chain to the previous handler and still reach C.
  The BIOS timer's stub calls INT 1Ch before acknowledging, as the real handler does. `dos.c` answers INT 20h, 21h, 27h,
  28h, 2Ah and 2Fh; `bios.c` the BIOS vectors and INT 33h.
- **INT 21h** has the console, file, directory, memory and process functions, with handles rather than FCBs: 29h is the
  one FCB call. Others answer invalid function. 52h gives a zeroed list of lists and 59h no extended error.
  The version reported is the config's, or `dos_machine_set_dos_version`'s.
- **Nothing blocks.** A service with nothing to give yet - a key, a line - moves the return address back over its INT,
  so the program asks again on the next instruction and timers, keys and frames run meanwhile.
- **EXEC** (4Bh, AL=0 or 3) runs `COMMAND` with `/C` itself, through `command.c`; offers the name to the host's
  `run_native`, which may stand in for it (demu's runner does for `LIB`); and otherwise loads the program into a child
  PSP. Nesting is kept in C, up to 8 deep.
- **Memory** is a chain of blocks from 1000h to the top of conventional memory, each with a control block a paragraph
  before it; MEM, the debugger, a process's exit and every allocation walk that one chain, stopping at the first link
  that does not hold. An executable or COM file is loaded into one block holding its PSP and image, given at least the
  header's MINALLOC paragraphs more and up to its MAXALLOC: FFFFh takes the whole of the largest free block, 0 takes
  MINALLOC alone (a MAXALLOC below MINALLOC is raised to it), and a minimum the largest block cannot meet refuses the
  load rather than taking less. A COM takes the largest block, as an executable asking for FFFFh does. The block is the
  first free one that holds the size chosen, as DOS allocates; INT 21h AH=48h stays first fit. A relocation must patch
  a word inside that block, or the load is `DD_MALFORMED`. A stack or entry point outside the block loads as DOS loads
  it.
- **Where state lives**: what a program can see - the memory control blocks, the PSP and its 20 handles, the
  environment (up to 32 KB), the BIOS data area, the keyboard buffer, the tick count - is in emulated memory, where
  programs read it directly. The 64-entry system file table and the searches are C state; a duplicated or inherited
  handle shares its entry, and with it the file position. Files themselves are the host's, by handle.
- **The shell** (`shell.c`) is the prompt `dos_machine_start_shell` shows: `mem`, `help` and `exit`, and the built-ins
  of `command.c` - the internal commands of COMMAND.COM, with `if`, `for` and `call` - on the same services a program
  calls. Pipes and batch files are refused, `for` runs built-ins only, and a `set` assignment changes nothing. At the
  prompt with no program running, `dos_machine_exec` leaves the processor alone and moves only the clock and the
  keyboard. `COMMAND.COM /C` handles up to eight nested commands without recursive dispatch; it reports deeper
  nesting and returns errorlevel 1.
- **The default environment** is `COMSPEC=C:\COMMAND.COM`, `PATH=C:\`, `TEMP=C:\` and `PROMPT=$p$g`;
  `dos_machine_set_environment` replaces it, up to 4 KB.

## Boot mode

`dos_machine_attach_drive` gives the BIOS floppies 00h and 01h and hard disks 80h and 81h, each a `dd_file_reader` and
`dd_file_writer` over an image wherever the host keeps it - a writer without `write_at` answers writes with a write
fault - with the geometry INT 13h reports and, when `extensions` asks, a hard disk's LBA calls (AH=41h-48h, EDD 1.1, at
most 127 sectors a call). `dos_machine_power_on` boots one, as the power switch would: `DD_NOT_FOUND` with the machine
stopped when there is nothing to boot. A program jumping to FFFF:0000 reboots the same way, keeping the drives, the
settings and the cycle count. `dos_machine_set_memory_kb` gives the machine 32 to 640 KB, kept across a power-on.

In boot mode the mapped DOS steps aside: the callbacks go straight to the BIOS, and the DOS on the disk installs its own
handlers. INT 13h returns with interrupts enabled; formatting a track fills a floppy's with F6h and a hard disk's with
zeros; a drive with no disk in it answers 80h and a drive that is not there 01h. The clock calls fail, as on a 5150,
which has no clock chip.

## The folder host

`folder-host.h` makes a `dos_host` from one host folder, presented as the whole of drive C. An application copies its
table, replaces the entries it overrides - the console, the clock, the native programs, the traces - and keeps the
folder's for the rest; `dos_folder_host_owner` reaches the application's object from those entries.

- **Names**: the guest sees 8.3 upper-case names. A host name that does not fit gets an alias, `~1` to `~999999`, and a
  name is found whatever its case.
- **The root** is the folder `dos_folder_host_set_root` mounts; a link chosen as the root is followed, but no link below
  it is, and links and special files are not shown to the guest. `.` and `..` are listed only below the root. Guest
  paths cannot climb above it, but it is not a security sandbox.
- **Files** are opened shared for reading, writing and deletion, up to 64 at once, with 32 searches and paths up to
  `DOS_FOLDER_PATH_MAX` (4096) bytes.
- **Free space** is the volume's, capped at 7FFFFFFFh bytes, the most a signed 32-bit count holds, or 32 MiB when the
  system will not say.
- **Its voice**: `dos_folder_host_set_verbose` logs each file opened or created and each trace line to the function
  `dos_folder_host_set_log` names; the host never prints.

## Disk images

- **Making**: `dos_disk_build_floppy` writes a 360 KB or 1440 KB floppy into the caller's memory from a boot sector
  and files, the system files first because the boot sector loads the first two entries. `dos_disk_build_hard_disk`
  writes a partitioned disk through a writer: C: as the primary partition, then logical drives in an extended
  partition until the disk is full or Z: is reached. Partitions start and end on a cylinder as FDISK makes them, are no
  larger than the layout's partition size, which FAT16 caps at 2047 MB, and are formatted as FORMAT lays a volume out.
  The image is sized first and given only the sectors that hold something, so a multi-gigabyte disk can be a sparse
  file. Two names that are one 8.3 name are `DD_EXISTS`.
- **Reading**: `dos_disk_read_volumes` lists a floppy's volume or a hard disk's partitions with the letters DOS 4.0
  gives them; `dos_disk_list` lists a FAT12 or FAT16 volume, skipping long-name entries; `dos_disk_read_file` copies a
  file out. A cluster chain that loops, leaves the volume or points below cluster 2, or an extended-partition link that
  cannot be read, is `DD_MALFORMED`; a link that leads nowhere ends the chain, as it does for DOS. FAT32 is not read.

## Looking at a machine

- **`debug.h`** disassembles one instruction (`dos_disassemble`), takes the registers at every step if asked
  (`dos_debug_capture_registers`), captures what a debugger shows - the registers, the PSP, free memory, the timer,
  the display mode and the next eight instructions from CS:IP (`dos_debug_capture`) - and formats it as text. It never
  changes the machine: it reads no port, latches no display memory and acknowledges no interrupt, so it can look as
  often as it likes. demu's `--state` and `--disasm` and dui's `dos_debug` are built on it.
- **`dos_machine_step`** runs one instruction, or one repetition of a string instruction, and draws nothing.
- **`dos_machine_read_memory` and `dos_machine_write_memory`** reach the whole address space - in the display window,
  the memory under it rather than display memory - and `dos_machine_video`, `dos_machine_mouse` and
  `dos_machine_text_screen` report what a person would see.
- **`dos_machine_set_trace`** writes a line for every interrupt the program calls through the host's `trace` entry.

## Where this lives

| Subject | Code |
| --- | --- |
| The instance, settings and results | `include/libdos/machine.h`, `src/emu/machine.c`, `src/emu/machine-state.h` |
| The host and drive tables | `include/libdos/host.h`, `src/emu/host.c` |
| The processor | `src/emu/cpu.c`: `missing_table`, `undefined`, `dos_cpu_step` |
| The chips | `src/emu/chips.c`, and the port map in `machine.c`'s `dos_io_read8` and `dos_io_write8` |
| The display | `src/emu/vga.c` (`dos_vga_set_mode`), `src/emu/rom-font.c`, made by `tools/make-font.ps1` |
| Sound | `src/emu/sound.c` |
| The BIOS, the mouse and boot mode | `src/emu/bios.c` |
| The mapped DOS | `src/emu/dos.c`, `src/emu/dos.h` |
| The shell and its commands | `src/emu/shell.c`, `src/emu/command.c` |
| Looking at a machine | `include/libdos/debug.h`, `src/emu/debug.c` |
| The folder host | `include/libdos/folder-host.h`, `src/host/folder-host.c` |
| Disk images | `include/libdos/disk-image.h`, `src/disk/disk-image.c` |
| dui's run, sound and pictures | `apps/dui/app.c`: `app_step`, `dui_run_frame`, `start_audio`, `submit_audio` |
| dui's agent session and allocator | `apps/dui/agent.c`, `apps/dui/heap.c` |
| The tools | [tools.md](tools.md) |
