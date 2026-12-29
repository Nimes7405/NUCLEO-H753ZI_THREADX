#!/usr/bin/env python3
"""TCP throughput benchmark against the NUCLEO-H753ZI TCP endpoint (port 5006).

The board (Tx-TelemetryRel) listens on TCP port 5006.  One connection does one
transfer, selected by a 12-byte little-endian request:

    u32 magic = 0x31544254 ("TBT1")
    u32 op    0 = sink (PC -> board), 1 = source (board -> PC)
    u32 length

The board answers with a 16-byte ready record (magic "TBR1", status 0), moves
exactly `length` bytes, then sends a 16-byte summary (magic "TBR1", status,
bytes, elapsed_ms) and closes the connection.

    tools/tcp_bench.py                     # 32 MiB each direction
    tools/tcp_bench.py --mb 64 --rounds 3
    tools/tcp_bench.py --mode tx           # board -> PC only (source)
    tools/tcp_bench.py --mode rx           # PC -> board only (sink)

Source data is a deterministic pattern (0xA5 ^ ((p % 1460) & 0xFF)) and is
verified on the PC unless --no-verify is given.
"""
import argparse
import socket
import struct
import sys
import time

REQ_MAGIC = 0x31544254        # "TBT1"
RSP_MAGIC = 0x31524254        # "TBR1"
OP_SINK = 0                   # PC -> board
OP_SOURCE = 1                 # board -> PC
CHUNK = 1460
HEADER = struct.Struct("<III")
REPLY = struct.Struct("<IIII")


def recv_exact(sock, n):
    buf = bytearray()
    while len(buf) < n:
        d = sock.recv(n - len(buf))
        if not d:
            raise RuntimeError(f"connection closed after {len(buf)}/{n} bytes")
        buf += d
    return bytes(buf)


def pattern_for_chunk(nbytes):
    pat = bytes((0xA5 ^ (i & 0xFF)) for i in range(CHUNK))
    reps = (nbytes // CHUNK) + 3
    return pat * reps


def run_once(host, port, op, nbytes, chunk=65536, timeout=60.0, verify=True):
    """Returns (pc_seconds, board_ms, data_errors)."""
    s = socket.create_connection((host, port), timeout=5.0)
    s.settimeout(timeout)
    try:
        s.sendall(HEADER.pack(REQ_MAGIC, op, nbytes))
        rsp = REPLY.unpack(recv_exact(s, REPLY.size))
        if rsp[0] != RSP_MAGIC or rsp[1] != 0:
            raise RuntimeError(f"bad ready reply {rsp!r}")

        data_errors = 0
        if op == OP_SINK:
            payload = bytes((i * 31 + 7) & 0xFF for i in range(65536))
            t0 = time.monotonic()
            sent = 0
            while sent < nbytes:
                n = min(len(payload), nbytes - sent)
                s.sendall(payload if n == len(payload) else payload[:n])
                sent += n
            rsp2 = REPLY.unpack(recv_exact(s, REPLY.size))
            t1 = time.monotonic()
        else:
            big = pattern_for_chunk(chunk) if verify else None
            t0 = time.monotonic()
            got = 0
            while got < nbytes:
                d = s.recv(min(chunk, nbytes - got))
                if not d:
                    raise RuntimeError(f"board closed after {got}/{nbytes} bytes")
                if verify:
                    off = got % CHUNK
                    if d != big[off:off + len(d)]:
                        data_errors += 1
                got += len(d)
            rsp2 = REPLY.unpack(recv_exact(s, REPLY.size))
            t1 = time.monotonic()

        if rsp2[0] != RSP_MAGIC or rsp2[1] != 0:
            raise RuntimeError(f"transfer failed, board reply {rsp2!r}")
        if rsp2[2] != nbytes:
            raise RuntimeError(f"board counted {rsp2[2]} of {nbytes} bytes")
        return t1 - t0, rsp2[3], data_errors
    finally:
        s.close()


def fmt_rate(nbytes, seconds):
    return (nbytes / seconds / (1024.0 * 1024.0),
            nbytes * 8.0 / seconds / 1e6)


def main():
    ap = argparse.ArgumentParser(description="NUCLEO-H753ZI TCP throughput benchmark")
    ap.add_argument("--host", default="192.168.1.220")
    ap.add_argument("--port", type=int, default=5006)
    ap.add_argument("--mb", type=float, default=32.0, help="MiB per transfer (default 32)")
    ap.add_argument("--mode", choices=["both", "rx", "tx"], default="both",
                    help="rx = PC->board sink, tx = board->PC source (default both)")
    ap.add_argument("--rounds", type=int, default=1)
    ap.add_argument("--chunk", type=int, default=65536, help="recv chunk size (tx)")
    ap.add_argument("--timeout", type=float, default=60.0)
    ap.add_argument("--no-verify", action="store_true",
                    help="skip source-pattern verification")
    args = ap.parse_args()

    nbytes = int(args.mb * 1024 * 1024)
    if nbytes <= 0:
        ap.error("--mb must be positive")
    modes = []
    if args.mode in ("both", "rx"):
        modes.append(("rx", OP_SINK, "PC->board (sink)"))
    if args.mode in ("both", "tx"):
        modes.append(("tx", OP_SOURCE, "board->PC (source)"))

    results = {}
    failures = 0
    for rnd in range(args.rounds):
        for key, op, label in modes:
            try:
                sec, board_ms, errs = run_once(
                    args.host, args.port, op, nbytes, args.chunk, args.timeout,
                    not args.no_verify)
            except Exception as e:
                print(f"round {rnd + 1} {key} ({label}): FAILED: {e}")
                failures += 1
                continue
            mbps, mbit = fmt_rate(nbytes, sec)
            print(f"round {rnd + 1} {key} ({label}): {args.mb:.1f} MiB in "
                  f"{sec:.3f} s = {mbps:.2f} MiB/s ({mbit:.1f} Mbit/s), "
                  f"board {board_ms} ms, data_errors={errs}")
            results.setdefault(key, []).append((mbps, mbit, sec, errs))

    print()
    for key, rows in results.items():
        best = max(rows, key=lambda r: r[0])
        avg_mbps = sum(r[0] for r in rows) / len(rows)
        errs = sum(r[3] for r in rows)
        print(f"{key}: rounds={len(rows)} mean={avg_mbps:.2f} MiB/s "
              f"({avg_mbps * 8.388608:.1f} Mbit/s) best={best[0]:.2f} MiB/s "
              f"({best[1]:.1f} Mbit/s) data_errors={errs}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
