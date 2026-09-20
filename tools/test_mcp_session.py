#!/usr/bin/env python3
"""End-to-end headless MCP session test for dui: exercises dos_open (folder, program, root+args), dos_type (text,
keys, hold_frames, refusals), dos_wait, dos_mouse, dos_step, dos_debug, status, snapshot, run_command, keys and
type_text, and pause/resume, without visible UI."""

import os
import sys
import tempfile

sys.dont_write_bytecode = True


def main():
    if len(sys.argv) < 3:
        print("usage: test_mcp_session.py <libdesktop_tools_dir> <dui_exe>", file=sys.stderr)
        return 2

    tools_dir, exe = sys.argv[1], sys.argv[2]
    sys.path.insert(0, tools_dir)
    from mcp_client import McpError, Session, ToolError, text_of  # noqa: E402

    failures = []

    def check(ok, what):
        print(("PASS  " if ok else "FAIL  ") + what, flush=True)
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory() as root:
        drive_dir = os.path.join(root, "drive")
        os.makedirs(drive_dir)
        with open(os.path.join(drive_dir, "HELLO.TXT"), "w", encoding="ascii") as f:
            f.write("Hello from DOS drive\n")
        if os.name == "posix":
            os.symlink("HELLO.TXT", os.path.join(drive_dir, "LINKNAME.TXT"))

        # Tiny COM program (outside drive_dir) that prints its PSP command-line tail via INT 21h AH=02h and exits 0.
        # ORG 100h:
        #   mov cl, [0080h]     ; 8A 0E 80 00
        #   xor ch, ch          ; 30 ED
        #   mov si, 0081h       ; BE 81 00
        # loop:
        #   jcxz done           ; E3 09
        #   lodsb               ; AC
        #   mov dl, al          ; 88 C2
        #   mov ah, 02h         ; B4 02
        #   int 21h             ; CD 21
        #   loop loop           ; E2 F7
        # done:
        #   mov ax, 4C00h       ; B8 00 4C
        #   int 21h             ; CD 21
        echo_com = os.path.join(root, "ECHOARG.COM")
        broken_exe = os.path.join(drive_dir, "BROKEN.EXE")
        with open(broken_exe, "wb") as f:
            f.write(b"MZ")
        with open(echo_com, "wb") as f:
            f.write(bytes([
                0x8A, 0x0E, 0x80, 0x00,
                0x30, 0xED,
                0xBE, 0x81, 0x00,
                0xE3, 0x09,
                0xAC,
                0x88, 0xC2,
                0xB4, 0x02,
                0xCD, 0x21,
                0xE2, 0xF7,
                0xB8, 0x00, 0x4C,
                0xCD, 0x21,
            ]))

        try:
            with Session(exe, allow="write,capture", timeout=60) as session:
                info = session.server.get("serverInfo", {})
                check(info.get("name") == "dui", f"serverInfo names dui ({info.get('name')})")
                check("DOS" in session.server.get("instructions", ""), "server instructions describe dui")

                tools = set(session.tools())
                expected = {"dos_open", "dos_type", "dos_wait", "dos_mouse", "dos_step", "dos_debug"}
                check(expected.issubset(tools), f"dui tools offered ({sorted(expected & tools)})")

                help_keys = session.call("help", {"topic": "keys"}, check=True)
                check("alt+key" in text_of(help_keys).lower(), "help keys topic explains Alt+key")

                # 1. Mount drive_dir and run dir via dos_type + wait_text.
                opened = session.call("dos_open", {"path": drive_dir}, check=True)["structuredContent"]
                check(opened.get("prompt") is True, "dos_open mounts folder at C:\\> prompt")
                check("cursor_x" in opened and "text_columns" in opened, "the view includes cursor and text size")

                typed = session.call("dos_type", {"text": "dir\n", "wait_text": "HELLO", "wait_s": 10},
                                     check=True)["structuredContent"]
                check(typed.get("matched") is True and "HELLO" in typed.get("screen", ""),
                      "dos_type runs DIR and waits for HELLO on text screen")
                if os.name == "posix":
                    check("LINKNAME" not in typed.get("screen", ""), "the folder listing omits symbolic links")

                # 2. Run external COM inside drive_dir with command-line args via root + args + wait_prompt.
                ran = session.call("dos_open", {
                    "path": echo_com,
                    "root": drive_dir,
                    "args": "MCP_OK_42",
                    "wait_text": "MCP_OK_42",
                    "wait_prompt": True,
                    "wait_s": 10,
                }, check=True)["structuredContent"]
                check(ran.get("matched") is True and "MCP_OK_42" in ran.get("screen", ""),
                      "dos_open runs external COM with root and args and waits for output + prompt")

                # 3. Mouse control using text-cell coordinates.
                moved = session.call("dos_mouse", {"action": "move", "col": 40, "row": 12},
                                     check=True)["structuredContent"]
                mouse = moved.get("mouse", {})
                check(mouse.get("x", 0) > 200 and mouse.get("y", 0) > 60,
                      f"dos_mouse moves by text cell ({mouse})")

                # 4. Wait by frames and deterministic stepping via dos_step.
                waited = session.call("dos_wait", {"frames": 5, "timeout_s": 10}, check=True)["structuredContent"]
                check(waited.get("matched") is True, "dos_wait waits for N emulated frames")

                before_frame = waited.get("frame", 0)
                stepped = session.call("dos_step", {"frames": 10, "pause_after": True},
                                       check=True)["structuredContent"]
                check(stepped.get("paused") is True and stepped.get("frame", 0) >= before_frame + 10,
                      f"dos_step pauses and advances exact frames ({before_frame} -> {stepped.get('frame')})")

                # 5. Debug inspection: registers, disassembly, and memory read (BDA at 0040:0000).
                dbg = session.call("dos_debug", {"segment": 0x0040, "offset": 0x0000, "length": 16},
                                   check=True)["structuredContent"]
                check("cs" in dbg.get("registers", {}) and len(dbg.get("disassembly", [])) > 0,
                      "dos_debug returns registers and disassembly")
                check(dbg.get("memory", {}).get("length") == 16 and len(dbg["memory"].get("hex", "")) > 0,
                      "dos_debug reads real-mode memory")

                # 6. A paused machine takes no typing; run_command machine_pause resumes it, as status says.
                refused = session.call("dos_type", {"text": "x"})
                check(refused.get("isError") is True and "paused" in text_of(refused),
                      "dos_type refuses a paused machine")
                session.call("run_command", {"command": "machine_pause"}, check=True)
                status = session.call("status", {}, check=True)["structuredContent"]
                check(status.get("paused") is False and "screen" in status,
                      "run_command machine_pause resumes after dos_step, and status says what the screen shows")

                # 7. The generic tools type into DOS too, paced like dos_type: type_text, then keys.
                session.call("type_text", {"text": "cls\n"}, check=True)
                cleared = session.call("dos_wait", {"gone": "MCP_OK_42", "timeout_s": 10},
                                       check=True)["structuredContent"]
                check(cleared.get("matched") is True, "type_text types CLS and Enter into DOS")
                session.call("keys", {"keys": ["d", "i", "r", "enter"]}, check=True)
                listed = session.call("dos_wait", {"text": "HELLO", "timeout_s": 10}, check=True)["structuredContent"]
                check(listed.get("matched") is True, "keys presses D, I, R and Enter in DOS")

                snapshot = session.call("snapshot", {}, check=True).get("structuredContent", {})
                screens = [n for n in snapshot.get("nodes", []) if n.get("name") == "DOS screen"]
                check(any("HELLO" in n.get("text", "") for n in screens), "snapshot shows the DOS screen's text")

                # 8. A key held for frames, a chord that is no key, and dui's own keys through keys.
                held = session.call("dos_type", {"keys": ["shift"], "hold_frames": 30},
                                    check=True)["structuredContent"]
                check(held.get("frame", 0) >= listed.get("frame", 0) + 30, "dos_type holds a key for hold_frames")
                unknown = session.call("dos_type", {"keys": ["no-such-key"]})
                check(unknown.get("isError") is True, "dos_type refuses a chord that is no key")
                session.call("keys", {"keys": ["f9"]}, check=True)
                paused = session.call("status", {}, check=True)["structuredContent"]
                session.call("keys", {"keys": ["f9"]}, check=True)
                resumed = session.call("status", {}, check=True)["structuredContent"]
                check(paused.get("paused") is True and resumed.get("paused") is False, "F9 through keys toggles pause")
                opening = session.call("run_command", {"command": "file_open_program"})
                check(opening.get("isError") is True, "Open Program is refused to a session")

                malformed = session.call("dos_open", {"path": broken_exe})
                check(malformed.get("isError") is True and "too small" in text_of(malformed),
                      "dos_open reports a malformed image as a tool error")
                prompt = session.call("status", {}, check=True)["structuredContent"]
                check(prompt.get("prompt") is True, "a failed load leaves the shell at its prompt")
                stopped = session.call("dos_type", {"text": "exit\n", "wait_text": "ABSENT_MARKER", "wait_s": 10},
                                       check=True)["structuredContent"]
                check(stopped.get("exited") is True and stopped.get("matched") is False,
                      "a stopped machine does not match an unmet wait condition")

                code = session.close()
                check(code == 0, f"session closes cleanly (exit code {code})")
        except (McpError, ToolError, ValueError, OSError) as e:
            check(False, f"dui MCP session ran: {e}")

    print(f"{len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())