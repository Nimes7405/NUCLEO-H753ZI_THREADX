#!/usr/bin/env python3
"""Link flap recovery test for Tx-TelemetryRel.

Cycles the board PHY down/up through the console (`net phy down`, `net phy up`),
waits for the PC to be able to ping the board again, and reports the recovery
time per cycle.  With --telemetry it also keeps acq+telem running and receives
the UDP TEL1 stream, so the store-and-forward replay is checked too.

    tools/link_flap_test.py --cycles 10
    tools/link_flap_test.py --cycles 100 --hold 1.0 --timeout 30
    tools/link_flap_test.py --cycles 20 --telemetry --csv /tmp/flap.csv

The software PHY power-down is the console diagnostic already used by
Tx-StoreForward; a real cable pull recovers faster on the PC side, but the
board/ARP/store-forward path is identical.
"""
import argparse
import contextlib
import io
import os
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from soak import BoardConsole, ping_once
import telemetry_rx


def pump_udp(sock, rx, seconds):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        try:
            data, addr = sock.recvfrom(2048)
        except socket.timeout:
            continue
        except BlockingIOError:
            break
        rx.handle(data, time.monotonic(), time.time(), addr)


def wait_recovery(host, timeout, sock=None, rx=None, rx_quiet=True):
    """Wait for ping; while waiting also drain the telemetry socket."""
    t0 = time.monotonic()
    end = t0 + timeout
    while time.monotonic() < end:
        now = time.monotonic()
        if sock is not None:
            while True:
                try:
                    data, addr = sock.recvfrom(2048)
                except socket.timeout:
                    break
                except BlockingIOError:
                    break
                if rx is not None:
                    rx.handle(data, time.monotonic(), time.time(), addr)
                    rx.progress(time.monotonic())
        if ping_once(host):
            return time.monotonic() - t0
        time.sleep(0.2)
    return None


def main():
    ap = argparse.ArgumentParser(description="NUCLEO-H753ZI link flap recovery test")
    ap.add_argument("--host", default="192.168.1.220")
    ap.add_argument("--serial", default="/dev/ttyACM0")
    ap.add_argument("--port", type=int, default=5005)
    ap.add_argument("--cycles", type=int, default=10)
    ap.add_argument("--hold", type=float, default=1.0,
                    help="seconds to keep the PHY powered down (default 1.0)")
    ap.add_argument("--timeout", type=float, default=30.0,
                    help="max seconds to wait for recovery per cycle")
    ap.add_argument("--telemetry", action="store_true",
                    help="also run acq+telem and verify the TEL1 stream")
    ap.add_argument("--csv", help="per-window CSV when --telemetry is used")
    ap.add_argument("--clear-sf", action="store_true",
                    help="delete existing SFB*.BIN backlog before the test")
    ap.add_argument("--drain-timeout", type=float, default=30.0,
                    help="max seconds to drain the SF backlog after each cycle")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    board = BoardConsole(args.serial)
    board.cmd("net log off")
    if args.clear_sf:
        print(board.cmd("sf clear").strip())

    sock = rx = None
    if args.telemetry:
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind(("0.0.0.0", args.port))
        sock.settimeout(0.05)
        rx = telemetry_rx.Receiver(args.csv, None, None, args.port, 10000.0,
                                   args.quiet)
        board.cmd("acq start")
        board.cmd("telem start")
        time.sleep(0.5)

    start = time.monotonic()
    ok_cycles = 0
    failures = []
    for cycle in range(1, args.cycles + 1):
        board.cmd("net phy down")
        t_down = time.monotonic()
        while time.monotonic() - t_down < args.hold:
            if sock is not None:
                try:
                    data, addr = sock.recvfrom(2048)
                    rx.handle(data, time.monotonic(), time.time(), addr)
                except (socket.timeout, BlockingIOError):
                    pass
            else:
                time.sleep(0.05)
        board.cmd("net phy up")
        rec = wait_recovery(args.host, args.timeout, sock, rx)
        if rec is None:
            failures.append(cycle)
            print(f"cycle {cycle}/{args.cycles}: FAILED (no ping within "
                  f"{args.timeout:.0f} s)")
        else:
            ok_cycles += 1
            if args.telemetry:
                # Let the store-and-forward replay drain before the next flap;
                # otherwise the backlog builds up and the test proves nothing.
                t_drain = time.monotonic()
                pending = None
                while time.monotonic() - t_drain < args.drain_timeout:
                    pump_udp(sock, rx, 0.5)
                    out = board.cmd("sf", 1.5)
                    for line in out.splitlines():
                        if line.startswith("sf:") and "pending=" in line:
                            for tok in line.split():
                                if tok.startswith("pending="):
                                    pending = int(tok.split("=")[1])
                    if pending == 0:
                        break
                print(f"cycle {cycle}/{args.cycles}: recovered in {rec:.2f} s, "
                      f"sf pending={pending} after {time.monotonic() - t_drain:.1f} s")
            else:
                print(f"cycle {cycle}/{args.cycles}: recovered in {rec:.2f} s")

    elapsed = time.monotonic() - start
    if args.telemetry:
        # Let the final in-flight window complete before stopping the stream.
        pump_udp(sock, rx, 1.5)
        board.cmd("telem stop")
        board.cmd("acq stop")
        pump_udp(sock, rx, 0.5)
        sock.close()
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rx.summary(elapsed)
        summary = out.getvalue()
        print(summary)
        rx.close()
    else:
        summary = ""

    board.cmd("net log on")
    link = board.cmd("net link")
    print(link.strip())
    board.close()

    print(f"link flap: {ok_cycles}/{args.cycles} recovered, "
          f"{len(failures)} failed, {elapsed:.1f} s total"
          + (f", failed cycles {failures}" if failures else ""))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
