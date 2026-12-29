#!/usr/bin/env python3
"""Long-run telemetry soak harness for Tx-TelemetryRel (24 h capable).

Starts the board stream over the USART3 console, receives the TEL1 UDP stream
in-process (same Receiver as tools/telemetry_rx.py), checks the board every
--check-every seconds (uptime via console + ICMP ping) so a reset is noticed,
then stops the stream, collects the board counters and writes a PASS/FAIL
report.

    tools/soak.py --duration 3600 --csv /tmp/soak.csv --report /tmp/soak.txt
    tools/soak.py --duration 86400 --csv /tmp/soak24h.csv --report /tmp/soak24h.txt --quiet
    tools/soak.py --no-console --duration 60   # board already streaming
    tools/soak.py --duration 60 --keep-running

The board needs `telem auto on` (or the harness sends `acq start`/`telem start`
itself).  The console is opened for the whole run; close tools/console.py first.
"""
import argparse
import contextlib
import io
import os
import select
import socket
import subprocess
import sys
import termios
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import telemetry_rx


class BoardConsole:
    def __init__(self, port):
        self.fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
        a = termios.tcgetattr(self.fd)
        a[0] = a[1] = a[3] = 0
        a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
        a[4] = a[5] = termios.B115200
        a[6][termios.VMIN] = 0
        a[6][termios.VTIME] = 0
        termios.tcsetattr(self.fd, termios.TCSANOW, a)
        time.sleep(0.1)
        self.drain()

    def _read_once(self, timeout):
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return b""
        try:
            return os.read(self.fd, 4096)
        except BlockingIOError:
            return b""

    def drain(self):
        out = bytearray()
        while True:
            d = self._read_once(0)
            if not d:
                break
            out += d
        return bytes(out).decode("utf-8", "replace")

    def cmd(self, text, timeout=3.0):
        self.drain()
        os.write(self.fd, text.encode() + b"\r")
        buf = bytearray()
        end = time.time() + timeout
        while time.time() < end:
            buf += self._read_once(0.05)
            if buf.endswith(b"> ") or b"\n> " in buf:
                break
        return bytes(buf).decode("utf-8", "replace")

    def close(self):
        os.close(self.fd)


def parse_uptime(text):
    for line in text.splitlines():
        line = line.strip()
        if line.startswith("uptime:"):
            try:
                return int(line.split()[1])
            except (IndexError, ValueError):
                return None
    return None


def ping_once(host):
    r = subprocess.run(["ping", "-c", "1", "-W", "1", host],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return r.returncode == 0


def main():
    ap = argparse.ArgumentParser(description="NUCLEO-H753ZI telemetry soak harness")
    ap.add_argument("--host", default="192.168.1.220")
    ap.add_argument("--port", type=int, default=5005)
    ap.add_argument("--serial", default="/dev/ttyACM0")
    ap.add_argument("--no-console", action="store_true",
                    help="do not open the console (board must already stream)")
    ap.add_argument("--duration", type=float, default=60.0,
                    help="seconds; 0 = until Ctrl-C")
    ap.add_argument("--csv", help="per-window CSV path")
    ap.add_argument("--report", help="write the summary/report text here")
    ap.add_argument("--check-every", type=float, default=60.0,
                    help="seconds between uptime/ping checks (default 60)")
    ap.add_argument("--quiet", action="store_true",
                    help="no receiver 1 s progress line")
    ap.add_argument("--max-loss-pct", type=float, default=0.1,
                    help="fail when datagram loss exceeds this percent")
    ap.add_argument("--allow-resets", action="store_true",
                    help="do not fail when the board uptime goes backwards")
    ap.add_argument("--keep-running", action="store_true",
                    help="leave acq/telem running at the end")
    args = ap.parse_args()

    board = None
    if not args.no_console:
        board = BoardConsole(args.serial)
        board.cmd("net log off")

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind(("0.0.0.0", args.port))
    sock.settimeout(0.2)

    rx = telemetry_rx.Receiver(args.csv, None, None, args.port, 10000.0, args.quiet)

    if board is not None:
        out = board.cmd("acq start")
        if "rc=0" not in out and "rc=-1" not in out:
            print(out.strip())
        out = board.cmd("telem start")
        if "started" not in out and "already" not in out:
            print(out.strip())

    start = time.monotonic()
    deadline = start + args.duration if args.duration > 0 else None
    next_check = start + args.check_every
    last_uptime = None
    resets = []
    checks = 0
    ping_fails = 0
    last_progress = start
    board_lines = []

    def receive_grace(sock, rx, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            try:
                data, addr = sock.recvfrom(2048)
            except socket.timeout:
                continue
            rx.handle(data, time.monotonic(), time.time(), addr)
            rx.progress(time.monotonic())

    print(f"soak listening on udp/{args.port}, duration "
          f"{'until Ctrl-C' if deadline is None else f'{args.duration:.0f} s'}")
    normal_exit = True
    try:
        while deadline is None or time.monotonic() < deadline:
            try:
                data, addr = sock.recvfrom(2048)
            except socket.timeout:
                data = None
            now = time.monotonic()
            if data is not None:
                rx.handle(data, now, time.time(), addr)
                rx.progress(now)

            if board is not None:
                board.drain()

            if now >= next_check:
                next_check = now + args.check_every
                checks += 1
                ok = ping_once(args.host)
                if not ok:
                    ping_fails += 1
                up = None
                if board is not None:
                    out = board.cmd("uptime")
                    up = parse_uptime(out)
                    if up is not None:
                        if last_uptime is not None and up < last_uptime:
                            resets.append((time.monotonic() - start,
                                           last_uptime, up))
                            print(f"\nsoak: BOARD RESET detected at "
                                  f"{now - start:.0f} s (uptime {last_uptime} -> {up})")
                        last_uptime = up
                print(f"\nsoak {now - start:.0f} s: windows={rx.windows_done} "
                      f"datagrams={rx.dgrams} lost={rx.lost_dgrams} "
                      f"crc={rx.crc_errors} ping={'ok' if ok else 'FAIL'} "
                      f"uptime={up} resets={len(resets)}")
                last_progress = now
    except KeyboardInterrupt:
        normal_exit = False

    # Let the window that was in flight at the deadline finish before stopping
    # the board, otherwise the last 500-frame window is always left partial.
    if normal_exit:
        receive_grace(sock, rx, 1.5)
    elapsed = time.monotonic() - start
    if board is not None and not args.keep_running:
        board.cmd("telem stop")
        board.cmd("acq stop")
    receive_grace(sock, rx, 0.5)
    sock.close()

    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        rx.summary(elapsed)
    summary = out.getvalue()
    print(summary)
    rx.close()

    dg_total = rx.dgrams + rx.lost_dgrams
    loss_pct = 0.0 if dg_total == 0 else 100.0 * rx.lost_dgrams / dg_total
    windows_lost = max(0, rx.expected_windows - rx.windows_done)
    fail_reasons = []
    if rx.windows_done == 0:
        fail_reasons.append("no windows received")
    if loss_pct > args.max_loss_pct:
        fail_reasons.append(f"datagram loss {loss_pct:.3f}% > {args.max_loss_pct}%")
    if rx.crc_errors or rx.bad_len or rx.bad_magic or rx.bad_version:
        fail_reasons.append("bad/CRC datagrams")
    if windows_lost > 0:
        fail_reasons.append(f"{windows_lost} windows lost")
    if rx.gap_events > 0:
        fail_reasons.append(f"{rx.gap_events} datagram gaps")
    if resets and not args.allow_resets:
        fail_reasons.append(f"{len(resets)} board reset(s)")

    if board is not None:
        for cmd in ("ver", "fault", "acq", "telem", "net status", "wdg"):
            board_lines.append(f"\n$ {cmd}\n{board.cmd(cmd).strip()}")
        board.close()

    result = "FAIL" if fail_reasons else "PASS"
    report_lines = [
        "Tx-TelemetryRel soak report",
        f"host={args.host} port={args.port} duration={elapsed:.1f}s",
        f"checks={checks} ping_failures={ping_fails} resets={len(resets)}",
        f"criteria: max_loss_pct={args.max_loss_pct} allow_resets={args.allow_resets}",
        f"result: {result}" + (f" ({'; '.join(fail_reasons)})" if fail_reasons else ""),
        "",
        "receiver summary:",
        summary.strip(),
        "",
        "board:",
        "".join(line + "\n" for line in board_lines),
    ]
    report = "\n".join(report_lines) + "\n"
    if args.report:
        with open(args.report, "w") as f:
            f.write(report)
        print(f"report written to {args.report}")
    print(f"soak {result}" + (f": {'; '.join(fail_reasons)}" if fail_reasons else ""))
    return 1 if fail_reasons else 0


if __name__ == "__main__":
    sys.exit(main())
