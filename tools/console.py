#!/usr/bin/env python3
"""Minimal serial console with local echo (stdlib only).

The Tx-Acq-FileLog firmware does not echo typed characters, so a raw
`busybox microcom` session looks dead until Enter is pressed. This wrapper
echoes locally and maps Enter to CR.

    tools/console.py [port]        default /dev/ttyACM0, 115200 8N1
    Ctrl-X                         exit
"""
import os
import select
import sys
import termios
import tty

PORT = sys.argv[1] if len(sys.argv) > 1 else "/dev/ttyACM0"


def open_port(port, baud=termios.B115200):
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
    a = termios.tcgetattr(fd)
    a[0] = a[1] = a[3] = 0
    a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    a[4] = a[5] = baud
    a[6][termios.VMIN] = 0
    a[6][termios.VTIME] = 0
    termios.tcsetattr(fd, termios.TCSANOW, a)
    return fd


def main():
    fd = open_port(PORT)
    interactive = os.isatty(0)
    old = termios.tcgetattr(0) if interactive else None
    if interactive:
        tty.setraw(0)

    try:
        while True:
            r, _, _ = select.select([0, fd], [], [], 0.2)
            if fd in r:
                d = os.read(fd, 4096)
                if d:
                    os.write(1, d)
            if 0 in r:
                d = os.read(0, 1)
                if not d or d == b"\x18":        # EOF or Ctrl-X
                    break
                if d in (b"\r", b"\n"):
                    os.write(1, b"\r\n")
                    os.write(fd, b"\r")
                elif d == b"\x7f":
                    os.write(1, b"\b \b")
                    os.write(fd, b"\x7f")
                else:
                    os.write(1, d)
                    os.write(fd, d)
    finally:
        if interactive:
            termios.tcsetattr(0, termios.TCSANOW, old)
        os.close(fd)


if __name__ == "__main__":
    main()
