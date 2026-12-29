#!/usr/bin/env python3
"""TLS client for the NUCLEO-H753ZI TLS node (route 2 P2).

Talks to the mbedTLS server in NUCLEO-H753ZI_THREADX_Tx-TlsNode
(TLS 1.2, ECDSA P-256 certificate). Standard library only.

After the handshake the server serves one command per line:
    ping / stat / echo <text> / stream <n> / uplink <n> / quit

    ./tls_client.py                     # handshake + protocol + 1 MiB each way
    ./tls_client.py --handshakes 100    # 100 handshakes, success rate + timing
    ./tls_client.py --cipher ECDHE-ECDSA-AES128-GCM-SHA256
    ./tls_client.py --bytes 4194304

Certificate verification is off by default: the server uses a self-signed
test certificate (CN=stm32h753-tlsnode, SAN IP:192.168.1.220). Pass
--verify to require a trusted certificate whose name matches --host.
"""

import argparse
import socket
import ssl
import sys
import time

PATTERN_MOD = 256


def pattern_bytes(length):
    return bytes((i & 0xFF) for i in range(length))


def make_context(cipher, verify):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    ctx.maximum_version = ssl.TLSVersion.TLSv1_2
    if verify:
        ctx.check_hostname = True
        ctx.verify_mode = ssl.CERT_REQUIRED
        ctx.load_default_certs()
    else:
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
    if cipher:
        ctx.set_ciphers(cipher)
    return ctx


def connect(host, port, ctx, retries=3):
    last = None
    for attempt in range(retries):
        try:
            raw = socket.create_connection((host, port), timeout=5.0)
            break
        except OSError as exc:
            last = exc
            time.sleep(0.05 * (attempt + 1))
    else:
        raise last
    raw.settimeout(20.0)
    t0 = time.perf_counter()
    tls = ctx.wrap_socket(raw, server_hostname=host)
    dt = (time.perf_counter() - t0) * 1000.0
    return tls, dt


def recv_line(tls, limit=512):
    buf = bytearray()
    while not buf.endswith(b"\n"):
        chunk = tls.recv(1)
        if not chunk:
            break
        buf += chunk
        if len(buf) >= limit:
            break
    return bytes(buf).decode("utf-8", "replace").strip()


def recv_exact(tls, count):
    buf = bytearray()
    while len(buf) < count:
        chunk = tls.recv(min(65536, count - len(buf)))
        if not chunk:
            raise IOError("connection closed after %d of %d bytes" % (len(buf), count))
        buf += chunk
    return bytes(buf)


def command(tls, text):
    tls.sendall(text.encode() + b"\n")
    return recv_line(tls)


def check_pattern(data, what):
    if data != pattern_bytes(len(data)):
        bad = sum(1 for i, b in enumerate(data) if b != (i & 0xFF))
        raise IOError("%s: %d of %d bytes do not match the i&0xFF pattern"
                      % (what, bad, len(data)))


def run_protocol(host, port, ctx, size):
    tls, hs_ms = connect(host, port, ctx)
    print("tls: %s:%d %s %s  handshake %.1f ms"
          % (host, port, tls.version(), tls.cipher()[0], hs_ms))

    reply = command(tls, "ping")
    print("tls: ping -> %s" % reply)
    if reply != "pong":
        raise IOError("ping reply was %r" % reply)

    reply = command(tls, "echo hello tlsnode")
    print("tls: echo -> %s" % reply)
    if reply != "hello tlsnode":
        raise IOError("echo reply was %r" % reply)

    reply = command(tls, "stat")
    print("tls: %s" % reply)

    tls.sendall(("stream %d\n" % size).encode())
    t0 = time.perf_counter()
    data = recv_exact(tls, size)
    stream_ms = (time.perf_counter() - t0) * 1000.0
    check_pattern(data, "stream")
    done = recv_line(tls)
    print("tls: stream %d bytes  client %.1f ms (%.2f Mbit/s)  server: %s"
          % (size, stream_ms, size * 8.0 / (stream_ms / 1000.0) / 1e6, done))
    if not done.startswith("done %d " % size):
        raise IOError("stream tail was %r" % done)

    payload = pattern_bytes(size)
    tls.sendall(("uplink %d\n" % size).encode())
    t0 = time.perf_counter()
    off = 0
    while off < size:
        chunk = payload[off:off + 16384]
        tls.sendall(chunk)
        off += len(chunk)
    uplink_ms = None
    done = recv_line(tls)
    uplink_ms = (time.perf_counter() - t0) * 1000.0
    print("tls: uplink %d bytes  client %.1f ms (%.2f Mbit/s)  server: %s"
          % (size, uplink_ms, size * 8.0 / (uplink_ms / 1000.0) / 1e6, done))
    if not done.startswith("ok %d " % size) or not done.endswith("pattern"):
        raise IOError("uplink reply was %r" % done)

    reply = command(tls, "stat")
    print("tls: %s" % reply)

    reply = command(tls, "quit")
    if reply != "bye":
        print("tls: quit reply was %r" % reply)
    tls.close()


def run_handshakes(host, port, ctx, count):
    ok = 0
    fail = 0
    times = []
    for i in range(count):
        try:
            tls, hs_ms = connect(host, port, ctx)
            reply = command(tls, "ping")
            if reply != "pong":
                raise IOError("ping reply was %r" % reply)
            command(tls, "quit")
            tls.close()
            ok += 1
            times.append(hs_ms)
        except Exception as exc:  # noqa: BLE001 - report and keep counting
            fail += 1
            print("tls: handshake %d failed: %s" % (i + 1, exc))
    if times:
        print("tls: handshakes ok=%d fail=%d  min=%.1f mean=%.1f max=%.1f ms"
              % (ok, fail, min(times), sum(times) / len(times), max(times)))
    else:
        print("tls: handshakes ok=%d fail=%d" % (ok, fail))
    return 0 if fail == 0 else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--host", default="192.168.1.220")
    ap.add_argument("--port", type=int, default=8443)
    ap.add_argument("--cipher", default="",
                    help="OpenSSL cipher list, e.g. ECDHE-ECDSA-AES128-GCM-SHA256")
    ap.add_argument("--bytes", type=int, default=1048576,
                    help="stream/uplink payload size (default 1 MiB)")
    ap.add_argument("--handshakes", type=int, default=0,
                    help="run N handshakes instead of the data tests")
    ap.add_argument("--verify", action="store_true",
                    help="verify the server certificate against the system store")
    args = ap.parse_args()

    ctx = make_context(args.cipher, args.verify)
    try:
        if args.handshakes > 0:
            return run_handshakes(args.host, args.port, ctx, args.handshakes)
        run_protocol(args.host, args.port, ctx, args.bytes)
    except Exception as exc:  # noqa: BLE001
        print("tls: FAILED: %s" % exc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
