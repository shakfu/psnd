#!/usr/bin/env python3
"""Drive the MHS REPL through a terminal and check what it prints.

psnd only runs its own editor, and only filters MicroHs's prompt and echo,
when stdin is a terminal, so piped input does not reach that code.

Usage: repl_test.py <psnd> <work_dir> <patched: ON|OFF>
"""

import fcntl
import os
import pty
import re
import select
import shutil
import signal
import struct
import subprocess
import sys
import termios
import time

TIMEOUT = 60
PROMPT = "mhs> "


def read_until_prompt(fd):
    """Output up to psnd's next prompt, without escape sequences."""
    raw = b""
    deadline = time.time() + TIMEOUT
    while time.time() < deadline:
        # A quiet period after the prompt: the editor redraws it per key
        ready = select.select([fd], [], [], 0.5)[0]
        text = re.sub(r"\x1b\[[0-9;?]*[A-Za-z]", "", raw.decode(errors="replace"))
        if not ready:
            if text.endswith(PROMPT):
                return text.replace("\r", "\n")
            continue
        try:
            raw += os.read(fd, 65536)
        except OSError:
            break
    sys.exit(f"no prompt from psnd, got:\n{raw.decode(errors='replace')}")


def send(fd, line, expected):
    """Type a line and return the output, which must have the expected line."""
    os.write(fd, line.encode() + b"\r")
    result = read_until_prompt(fd)
    # psnd prompts again after 5s even if MicroHs is still busy, and then
    # prints the late result under the next line it is given.
    deadline = time.time() + TIMEOUT
    while expected and expected not in result.split("\n"):
        if time.time() > deadline:
            sys.exit(f"{line!r}: no output line {expected!r}, got:\n{result}")
        os.write(fd, b"\r")
        result += read_until_prompt(fd)
    return result


def check_stop(fd):
    """:stop and Ctrl-C end a running line, whether it sleeps or computes."""
    count = "mapM_ (\\i -> putStrLn (\"n\" ++ show i) >> midiSleep 200) [1..%d::Int]"
    # Long enough for psnd to prompt again while it runs
    os.write(fd, (count % 300).encode() + b"\r")
    if "n9" not in read_until_prompt(fd).split("\n"):
        sys.exit("the line to stop did not start")
    result = send(fd, ":stop", "Playback stopped")
    if "user interrupt" not in result or "n300" in result:
        sys.exit(f":stop did not stop the line, got:\n{result}")
    if re.search(r"^n\d", send(fd, "6*8", "48"), re.M):
        sys.exit("the line went on after :stop")

    for line in (count % 300, "sum [1..]"):
        os.write(fd, line.encode() + b"\r")
        # Let it run for a while. Reading keeps psnd from blocking on its output.
        started = time.time()
        while time.time() < started + 1.5:
            if select.select([fd], [], [], 0.1)[0]:
                os.read(fd, 65536)
        os.write(fd, b"\x03")
        result = read_until_prompt(fd)
        if "user interrupt" not in result or "All notes off" not in result:
            sys.exit(f"Ctrl-C did not stop {line!r}, got:\n{result}")
        send(fd, "6*8", "48")


def main():
    psnd, work_dir, patched = sys.argv[1:]
    shutil.rmtree(work_dir, ignore_errors=True)
    os.makedirs(work_dir)

    # (input, expected output line or None)
    cases = [("6*7", "42"), ('putStrLn ("a" ++ "> b")', "a> b")]
    # The REPL's MicroHs is a child process. If it is forked without an exec,
    # CoreMIDI cannot open the port there and may abort.
    with open(os.path.join(work_dir, "IsOpen.hs"), "w") as f:
        f.write("module IsOpen(main) where\nimport Midi\n"
                "main :: IO ()\nmain = midiIsOpen >>= print\n")
    is_open = subprocess.run([psnd, "mhs", "-r", "IsOpen.hs"], cwd=work_dir, check=True,
                             stdout=subprocess.PIPE, text=True, timeout=TIMEOUT).stdout
    missing = subprocess.run([psnd, "mhs", "-sf", "missing.sf2", "-r", "IsOpen.hs"], cwd=work_dir,
                             stderr=subprocess.PIPE, stdout=subprocess.PIPE, text=True,
                             timeout=TIMEOUT)
    if missing.returncode == 0 or "Failed to load soundfont" not in missing.stderr:
        sys.exit(f"-sf with a missing file: exit {missing.returncode}, {missing.stderr!r}")
    cases.append(("import Midi", None))
    cases.append(("midiIsOpen >>= print", is_open.split()[-1]))
    cases.append(('midiListPorts >>= \\n -> putStrLn ("ports " ++ show (n >= 0))', "ports True"))
    # Commands run in the child, which owns the MIDI port and the synth
    cases.append((":list", "MIDI outputs:"))
    cases.append((":sf missing.sf2", "Failed to load soundfont: missing.sf2"))
    cases.append((":panic", "All notes off"))
    # Without a colon these are Haskell names
    cases.append(("let s = 5 in s", "5"))
    if patched == "ON":
        # patches/0001-interactive-run-and-print.diff
        cases.append(("return (40+3) :: IO Int", "43"))

    pid, fd = pty.fork()
    if pid == 0:
        os.chdir(work_dir)
        # A size of 0x0 makes the editor ask the terminal, and nothing answers
        fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
        os.execv(psnd, [psnd, "mhs"])
    try:
        output = read_until_prompt(fd)
        for line, expected in cases:
            output += send(fd, line, expected)
        if "mhsmhs" in output:
            sys.exit(f"MicroHs's own prompt was not removed, got:\n{output}")
        check_stop(fd)
    finally:
        os.kill(pid, signal.SIGTERM)
        os.close(fd)
        os.waitpid(pid, 0)
    print("MHS REPL test passed")


if __name__ == "__main__":
    main()
