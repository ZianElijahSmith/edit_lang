#!/usr/bin/env python3
"""read_key, read_secret and window_size at a real terminal (a pseudo-terminal). usage: tests/keys.py ./edit_lang

The program prints "ready" when it's about to wait, so the test never types too early."""
import fcntl, os, pty, struct, sys, termios, time

BIN = sys.argv[1]


def run(code, typed, size=(24, 80)):
    child, terminal = pty.fork()
    if child == 0: os.execv(BIN, [BIN, "-e", 'read_line()\n' + code])
    fcntl.ioctl(terminal, termios.TIOCSWINSZ, struct.pack("HHHH", *size, 0, 0))
    before, shown = termios.tcgetattr(terminal), b""
    os.write(terminal, b"\n")               # only now, so that the window has its size
    for keys in typed:
        while not shown.endswith(b"ready\r\n") and not shown.endswith(b": "): shown += os.read(terminal, 4096)
        after = shown
        time.sleep(0.03)                    # from "ready" to read_key
        os.write(terminal, keys)
        while shown == after: shown += os.read(terminal, 4096)
    try:
        while part := os.read(terminal, 4096): shown += part
    except OSError: pass
    os.waitpid(child, 0)
    return [line for line in shown.decode().replace("\r", "").split("\n") if line and line != "ready"], before


KEYS = {b"a": "a", "é".encode(): "é", b"\r": "enter", b"\t": "tab", b"\x7f": "backspace", b"\x1b": "escape", b"\x18": "ctrl+x", b"\x1a": "ctrl+z", b"\x1bx": "alt+x",
        b"\x1b[A": "up", b"\x1bOB": "down", b"\x1b[1;5C": "ctrl+right", b"\x1b[3~": "delete", b"\x1b[6~": "page_down", b"\x1b[Z": "shift+tab", b"\x1bOP": "f1", b"\x1b[15~": "f5",
        b"\x1b[99~": "unknown"}
failed = 0


def same(what, got, expected):
    global failed
    if got != expected: failed += 1; print(f"FAIL {what}: {got}, expected {expected}")


same("keys", run(f'for i in range({len(KEYS)}) do\n  print_string("ready")\n  print_string(read_key())\nend', KEYS)[0], list(KEYS.values()))
same("no key in time", run("print_value(read_key(20))", [])[0], ["0"])
same("Ctrl+C", run('print_string("ready")\nread_key()\nprint(5)', [b"\x03"])[0], ["edit: interrupted (Ctrl+C) in top level, line 4"])
same("a secret isn't shown", run('x = read_secret("Password: ")\nprint_string("it was #{x}")', [b"abc\n"])[0], ["Password: ", "it was abc"])
same("the window", run('s = window_size()\nprint_string("#{map_get(s, "width")} x #{map_get(s, "height")}")', [], (33, 101))[0], ["101 x 33"])
print(f"{failed} failed")
sys.exit(1 if failed else 0)
