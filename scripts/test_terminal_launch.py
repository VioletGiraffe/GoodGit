#!/usr/bin/env python3
"""Checks that a packaged terminal UI starts, draws and exits, on Linux and macOS.

Usage: test_terminal_launch.py <command> [argument...]

Runs the command in a pseudo-terminal, in a new git repository holding one untracked file. Waits for the file's name on
the screen, then sends Alt+X. Exit code 0 when the program shows the file and exits with 0. Needs git.
"""

import fcntl
import os
import pty
import select
import struct
import subprocess
import sys
import tempfile
import termios
import time

FILE_NAME = "untracked-file.txt"
TIMEOUT_SECONDS = 60


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    command = [os.path.abspath(sys.argv[1])] + sys.argv[2:]

    with tempfile.TemporaryDirectory() as repository:
        subprocess.run(["git", "init", "-q", repository], check=True)
        with open(os.path.join(repository, FILE_NAME), "w") as file:
            file.write("text\n")

        pid, terminal = pty.fork()
        if pid == 0:
            try:
                fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 30, 100, 0, 0))
                os.chdir(repository)
                os.environ["TERM"] = "xterm-256color"
                os.environ["LC_ALL"] = "en_US.UTF-8" if sys.platform == "darwin" else "C.UTF-8"
                os.execv(command[0], command)
            except OSError as error:
                print(f"{command[0]}: {error}", flush=True)
            os._exit(127)

        output = b""
        shown = False
        deadline = time.monotonic() + TIMEOUT_SECONDS
        while time.monotonic() < deadline:
            if not select.select([terminal], [], [], 1)[0]:
                continue
            try:
                chunk = os.read(terminal, 65536)
            except OSError:  # Linux: the program has exited
                break
            if not chunk:  # macOS: the same
                break
            output += chunk
            if not shown and FILE_NAME.encode() in output:
                shown = True
                os.write(terminal, b"\x1bx")

        status = None
        while status is None and time.monotonic() < deadline + 5:
            finished, code = os.waitpid(pid, os.WNOHANG)
            if finished:
                status = os.waitstatus_to_exitcode(code)
            else:
                time.sleep(0.1)
        if status is None:
            os.kill(pid, 9)

    if shown and status == 0:
        print(f"{sys.argv[1]}: shows the repository and exits")
        return 0
    print(output.decode(errors="replace"))
    print(f"{sys.argv[1]}: file shown: {shown}, exit code: {status}")
    return 1


sys.exit(main())
