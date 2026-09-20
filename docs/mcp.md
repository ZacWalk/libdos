# dui MCP server

`dui -mcp` serves the DOS emulator over the Model Context Protocol (MCP) on stdin
and stdout so an agent — a coding assistant, a game-playing model or an automated
test — can launch, control, inspect and debug 16-bit DOS programs. The shared
protocol, switches, permission tiers, generic tools (`status`, `diagnostics`,
`help`, `list_windows`, `snapshot`, `act`, `press`, `set_text`, `run_command`,
`keys`, `type_text`, `wait_until_idle`, `screenshot`, `log_read` and the rest),
`-tool:` single-shot mode and Python client belong to
[libdesktop's docs/mcp.md](../../libdesktop/docs/mcp.md).

## Configuration

Register `dui.exe` (or `./exe/dui` on Linux, `./exe/dui.app/Contents/MacOS/dui` on
macOS) as a stdio MCP server. Add `write` so the agent can launch DOS programs and
send keyboard/mouse input, and `capture` for screenshots. Optionally append a
folder or program path (or `-r <dir> <program>`) to `args`. libdesktop's
`tools/mcp_client.py --exe .\exe\dui.exe --allow write,capture --config copilot`
(or `vscode`, `claude`) prints the entry.

**VS Code (`.vscode/mcp.json`):**

```json
{
  "servers": {
    "dui": {
      "type": "stdio",
      "command": "C:\\path\\to\\dui.exe",
      "args": ["-mcp", "-mcp-allow:write,capture"]
    }
  }
}
```

**GitHub Copilot CLI (`%USERPROFILE%\.copilot\mcp-config.json`), Claude Desktop or Cursor:**

```json
{
  "mcpServers": {
    "dui": {
      "type": "stdio",
      "command": "C:\\path\\to\\dui.exe",
      "args": ["-mcp", "-mcp-allow:write,capture"]
    }
  }
}
```

Add `-mcp-ui:visible` to watch the emulated screen on the desktop while the
agent drives it. By default the window stays out of sight and muted (run
`machine_sound` if audio is wanted).

## Permission tiers

| Tier | Allows in dui |
|------|---------------|
| (none) | `status`, `help`, `list_windows`, `snapshot`, `diagnostics`, `log_read`, `wait_until_idle`, `dos_wait`, `dos_debug` |
| `write` | `dos_open` (a DOS program can write files inside its mounted `C:` folder), `dos_type`, `dos_mouse`, `dos_step`, `run_command` (`machine_reset`, `machine_pause`, `machine_sound`, `help_about_dui`), `keys`, `type_text`, `act`, `press` |
| `capture` | `screenshot` (captures VGA/EGA/CGA graphics and text screens) |
| Refused | `file_open_program` and `file_open_folder`, which would leave a dialog on the user's desktop - `dos_open` does what they do - and `file_exit`, which ends the session: close stdin instead |

A guest CPU fault halts execution without closing the MCP session so the agent
can inspect `status` (`faulted`, `error`) and `dos_debug`, then recover with
`run_command machine_reset` or `dos_open`.

## Application tools

| Tool | Tier | Purpose |
|------|------|---------|
| `dos_open` | `write` | Mounts a host folder as `C:` or runs a `.exe`/`.com` with optional `root` (like `-r`), `args`, `wait_text` and `wait_prompt` |
| `dos_type` | `write` | Sends `text` and/or named `keys` (including `alt+key`, `f10` and dui's own keys directly to DOS), paced frame-by-frame, each of `keys` held for `hold_frames` frames where asked, with optional `wait_text` or `wait_prompt` |
| `dos_wait` | `read` | Waits until `text` appears or `gone` disappears on the text screen, `prompt: true` returns to `C:\>`, or `frames` elapse |
| `dos_mouse` | `write` | Moves, clicks, double-clicks, right-clicks, middle-clicks or drags the INT 33h mouse in DOS pixel (`x`, `y`) or 0-based text-cell (`col`, `row`) coordinates |
| `dos_step` | `write` | Executes an exact number of 60 Hz emulated frames synchronously (`frames`, `pause_after` defaults to `true`) |
| `dos_debug` | `read` | Reads 8086/386 registers, flags, DOS PSP/memory/handles, disassembly at `CS:IP`, and an optional hex/ASCII dump at `segment`:`offset` |

`status`, and the tools above that act, report `program`, `prompt`, `mode`,
`render_mode` (`text` or `graphics`), `width`, `height`, `paused`, `sound`,
`drive`, `faulted`, `exited`, `exit_code`, `error`, `message` (what dui last
reported, which a headless or agent run shows in no dialog), `frame`, `cycles`,
`mouse` (`x`, `y`, `buttons`), and in text modes `text_columns`, `text_rows`,
`cursor_x`, `cursor_y` and the full `screen` text; the tools that wait add
`matched`, which is false if the machine stops before meeting the condition.
`dos_open` returns a tool error if a program cannot be loaded, leaving the
shell prompt available. `snapshot` shows the screen as the canvas's `DOS screen` node, whose
text is the text screen, or the graphics mode. `diagnostics` counts the frames,
cycles, instructions and keys queued, and for dui's allocator the live bytes and
blocks, the peak bytes and the allocations it refused.

`keys` and `type_text` type into DOS as a person does, paced through the same
queue as `dos_type`, but `keys` runs dui's own commands for their keys first, as a
keyboard does: F9 pauses, Ctrl+R resets. For games that read keys held
continuously rather than buffered keystrokes, give `dos_type` `hold_frames`, or
use `dos_step` for frame-accurate control. `wait_until_idle` waits for the queued
keys and mouse events too.

## Example workflows

**Drive a DOS utility or file manager (such as XTree):**

1. Call `dos_open` with `path="C:\\tools\\XTREE.EXE"`, `root="C:\\project"`, `wait_text="XTREE"`.
2. Navigate menus with `dos_type` (`keys=["down", "enter"]` or `keys=["alt+f"]`) and read the updated text screen returned directly by the tool.
3. Click text cells with `dos_mouse` (`col=12, row=4`) or inspect graphics modes with `screenshot`.

**Run and debug a freshly compiled DOS program:**

1. Compile with `demu --cc prog.c`, then call `dos_open` (`path="...\\prog.com"`, `args="/v"`, `wait_prompt=true`).
2. If the program hangs or faults, call `dos_debug` (optionally with `segment` and `offset`) to read `CS:IP`, registers, disassembly and RAM, then `dos_step` to step frame by frame.

**Drive a session from the command line with libdesktop's Python client:**

```powershell
python ..\libdesktop\tools\mcp_client.py --exe .\exe\dui.exe --allow write,capture `
  --call dos_type "text=dir\n" wait_text="bytes free" `
  --call screenshot path=dos.png
```

## Testing

`cmake/dui.cmake` registers dui's tests with its target:

```powershell
.\dd.ps1 test -L headless                # libdos-dui, dui_selftest, dui-agent and dui-mcp among them
```

`dui-agent` runs libdesktop's generic smoke test and `dui-mcp`
([tools/test_mcp_session.py](../tools/test_mcp_session.py)) exercises `dos_open`,
`dos_type`, `dos_wait`, `dos_mouse`, `dos_step`, `dos_debug`, `status`,
`snapshot`, `run_command`, `keys`, `type_text` and pause/resume out of sight.