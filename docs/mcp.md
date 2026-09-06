# dui MCP server

`dui -mcp` serves the DOS emulator over the Model Context Protocol (MCP) on stdin
and stdout so an agent — a coding assistant, a game-playing model or an automated
test — can launch, control, inspect and debug 16-bit DOS programs. The shared
protocol, switches, permission tiers, generic window tools (`ui_state`,
`ui_controls`, `ui_act`, `ui_input`, `command_list`, `command_run`, `screenshot`,
`coverage`), `-tool:` single-shot mode and Python client belong to
[libdesktop's docs/mcp.md](https://github.com/ZacWalk/libdesktop/blob/main/docs/mcp.md).

## Configuration

Register `dui.exe` (or `./exe/dui` on Linux/macOS) as a stdio MCP server. Add
`write` so the agent can launch DOS programs and send keyboard/mouse input, and
`capture` for graphics-mode screenshots. Optionally append a folder or program
path (or `-r <dir> <program>`) to `args`.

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
agent drives it. By default the window stays out of sight and muted (toggle
**Machine > Sound** if audio is wanted).

## Permission tiers

| Tier | Allows in dui |
|------|---------------|
| (none) | `status`, `help`, `ui_state`, `ui_controls`, `command_list`, `command_run` (Pause, Reset, Sound), `dos_wait`, `dos_debug`, `diagnostics`, `log_read` |
| `write` | `dos_open` (a DOS program can write files inside its mounted `C:` folder), `dos_type`, `dos_mouse`, `dos_step`, `ui_act`, `ui_input` |
| `capture` | `screenshot` (captures VGA/EGA/CGA graphics and text screens) |
| Refused | `file_exit` (left to a user watching `-mcp-ui:visible`; close stdin to end the session) |

A guest CPU fault halts execution without closing the MCP session so the agent
can inspect `ui_state` (`faulted`, `error`) and `dos_debug`, then recover with
`command_run machine_reset` or `dos_open`.

## Application tools

| Tool | Tier | Purpose |
|------|------|---------|
| `dos_open` | `write` | Mounts a host folder as `C:` or runs a `.exe`/`.com` with optional `root` (like `-r`), `args`, `wait_text` and `wait_prompt` |
| `dos_type` | `write` | Sends `text` and/or named `keys` (including `alt+key` and `f10` directly to DOS, bypassing the menu bar), paced frame-by-frame, with optional `wait_text` or `wait_prompt` |
| `dos_wait` | `read` | Waits until `text` appears or `gone` disappears on the text screen, `prompt: true` returns to `C:\>`, or `frames` elapse |
| `dos_mouse` | `write` | Moves, clicks, double-clicks, right-clicks, middle-clicks or drags the INT 33h mouse in DOS pixel (`x`, `y`) or 0-based text-cell (`col`, `row`) coordinates |
| `dos_step` | `write` | Executes an exact number of 60 Hz emulated frames synchronously (`frames`, `pause_after` defaults to `true`) |
| `dos_debug` | `read` | Reads 8086/386 registers, flags, DOS PSP/memory/handles, disassembly at `CS:IP`, and an optional hex/ASCII dump at `segment`:`offset` |

`ui_state` reports `program`, `prompt`, `mode`, `render_mode`, `width`, `height`,
`paused`, `sound`, `drive`, `faulted`, `exited`, `exit_code`, `error`, `frame`,
`cycles`, `mouse` (`x`, `y`, `buttons`), and in text modes `text_columns`,
`text_rows`, `cursor_x`, `cursor_y` and the full `screen` text.

For games that read keys held continuously rather than buffered keystrokes, use
libdesktop's `ui_input` with `key-down`, `hold` and `key-up`, or `dos_step` for
frame-accurate control.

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

```powershell
.\dd.ps1 test -L headless                # runs dui_selftest, dui-agent and dui-mcp
```

`dui-agent` runs libdesktop's generic smoke test and `dui-mcp`
([tools/test_mcp_session.py](../tools/test_mcp_session.py)) exercises `dos_open`,
`dos_type`, `dos_wait`, `dos_mouse`, `dos_step`, `dos_debug` and pause/resume
out of sight.
