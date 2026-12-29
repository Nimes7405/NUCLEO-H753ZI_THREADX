#!/usr/bin/env python3
"""Receiver for the NUCLEO-H753ZI telemetry stream (TEL1 protocol).

Every datagram is one chunk of a 500-frame acquisition window:

    32 B header | frames x channels x u16 samples | 4 B CRC-32
    header: magic 'TEL1', version, channels, frames, seq, window,
            t_ms, epoch, window_frames, chunk, chunks, flags

`epoch` is RTC Unix seconds from the board (0 while the RTC is unset).
`window` is the acquisition window index; a stream reconstructed from the
board's SD store-and-forward buffer stays in window order with no seq gaps.

Run on the PC while the board streams (`acq start`, `telem start`):

    tools/telemetry_rx.py                      # summary after Ctrl-C
    tools/telemetry_rx.py --duration 60        # timed run
    tools/telemetry_rx.py --csv windows.csv    # per-window stats rows
    tools/telemetry_rx.py --raw frames.csv     # per-frame samples (big)
    tools/telemetry_rx.py --pcap tel.pcap      # all datagrams, Wireshark-ready
"""
import argparse
import socket
import struct
import sys
import time
import zlib

HDR = struct.Struct("<IBBHIIIIHHHH")
MAGIC = 0x314C4554            # "TEL1"
VERSION = 1
HDR_LEN = HDR.size
CRC_LEN = 4


def fmt_uint(n):
    return f"{n:,}".replace(",", " ")


def ip_to_int(ip):
    return struct.unpack("!I", socket.inet_aton(ip))[0]


def ipv4_checksum(hdr):
    total = 0
    for i in range(0, len(hdr), 2):
        total += (hdr[i] << 8) | hdr[i + 1]
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (~total) & 0xFFFF


def local_ip_for(addr):
    """Local address the OS would use to reach addr (no packet is sent)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(addr)
        return s.getsockname()[0]
    except OSError:
        return "0.0.0.0"
    finally:
        s.close()


class Receiver:
    def __init__(self, csv_path, raw_path, pcap_path, port, rate_hz, quiet):
        self.csv = open(csv_path, "w") if csv_path else None
        self.raw = open(raw_path, "w") if raw_path else None
        self.pcap = open(pcap_path, "wb") if pcap_path else None
        self.pcap_path = pcap_path
        self.pcap_packets = 0
        self.pcap_id = 0
        self.local_ip = None
        self.local_port = port
        if self.pcap:
            # classic pcap, link type 101 (DLT_RAW): every record is a bare
            # IPv4 packet (hand-built, since we only got the UDP payload)
            self.pcap.write(struct.pack("<IHHiIII", 0xA1B2C3D4, 2, 4, 0, 0, 65535, 101))
        self.rate_hz = rate_hz
        self.quiet = quiet
        self.headers_written = False
        self.channels = 0

        self.t0 = None
        self.last_progress = 0.0

        self.dgrams = 0
        self.bytes = 0
        self.bad_magic = 0
        self.bad_version = 0
        self.bad_len = 0
        self.crc_errors = 0

        self.seq_max = -1
        self.seq_seen = set()
        self.lost_dgrams = 0
        self.dup = 0
        self.reordered = 0
        self.gap_events = 0

        self.pending = {}          # window -> {"chunks": {idx: bytes}, "frames": n, ...}
        self.windows_done = 0
        self.windows_incomplete = 0
        self.frames_done = 0
        self.first_window = None
        self.max_window = -1
        self.window_frames = 0
        self.expected_windows = 0
        self.restarts = 0

        self.win_intervals = []
        self.interval_decimation = 1
        self.last_win_arrival = None
        self.first_epoch = None

    # ---- csv ---------------------------------------------------------------
    def write_headers(self, channels):
        self.channels = channels
        if self.csv:
            cols = ["window", "epoch_s", "t_ms", "frames", "arrival_ms"]
            for c in range(channels):
                cols += [f"ch{c}_min", f"ch{c}_max", f"ch{c}_avg"]
            self.csv.write(",".join(cols) + "\n")
        if self.raw:
            cols = ["window", "frame"] + [f"ch{c}" for c in range(channels)]
            self.raw.write(",".join(cols) + "\n")
        self.headers_written = True

    # ---- window bookkeeping -----------------------------------------------
    def flush_lost_windows(self, upto_window):
        """Windows older than upto_window will never be completed."""
        for w in sorted(self.pending.keys()):
            if w >= upto_window:
                break
            self.pending.pop(w)
            self.windows_incomplete += 1

    def complete_window(self, w, state, arrival):
        self.pending.pop(w, None)       # before the flush, or it eats w itself
        self.flush_lost_windows(w + 1)

        if state["epoch"] and self.first_epoch is None:
            self.first_epoch = state["epoch"]

        payload = b"".join(state["chunks"][c] for c in sorted(state["chunks"]))
        n_frames = len(payload) // (2 * self.channels)
        samples = struct.unpack(f"<{n_frames * self.channels}H", payload)

        mins = [65535] * self.channels
        maxs = [0] * self.channels
        sums = [0] * self.channels
        for i in range(n_frames):
            base = i * self.channels
            for c in range(self.channels):
                v = samples[base + c]
                if v < mins[c]:
                    mins[c] = v
                if v > maxs[c]:
                    maxs[c] = v
                sums[c] += v
        avgs = [s // max(1, n_frames) for s in sums]

        arr_ms = (arrival - self.t0) * 1000.0
        if self.csv:
            row = [str(w), str(state["epoch"]), str(state["t_ms"]),
                   str(state["frames"]), f"{arr_ms:.1f}"]
            for c in range(self.channels):
                row += [str(mins[c]), str(maxs[c]), str(avgs[c])]
            self.csv.write(",".join(row) + "\n")

        if self.raw:
            for i in range(n_frames):
                base = i * self.channels
                vals = [str(samples[base + c]) for c in range(self.channels)]
                self.raw.write(f"{w},{i}," + ",".join(vals) + "\n")

        self.windows_done += 1
        self.frames_done += n_frames

        if self.last_win_arrival is not None:
            self.win_intervals.append((arrival - self.last_win_arrival) * 1000.0)
            # A 24 h soak is ~1.7 M windows: keep the jitter sample bounded by
            # halving the list (uniform decimation) instead of growing forever.
            if len(self.win_intervals) > 100000:
                self.win_intervals = self.win_intervals[::2]
                self.interval_decimation *= 2
        self.last_win_arrival = arrival

    # ---- pcap ---------------------------------------------------------------
    def write_pcap(self, data, wall, src_addr):
        if not self.pcap:
            return
        src_ip = ip_to_int(src_addr[0])
        dst_ip = ip_to_int(self.local_ip or "0.0.0.0")
        udp_len = 8 + len(data)
        total_len = 20 + udp_len
        ip = struct.pack("!BBHHHBBHII", 0x45, 0, total_len, self.pcap_id & 0xFFFF,
                         0x4000, 64, 17, 0, src_ip, dst_ip)
        ip = ip[:10] + struct.pack("!H", ipv4_checksum(ip)) + ip[12:]
        udp = struct.pack("!HHHH", src_addr[1], self.local_port, udp_len, 0)
        pkt = ip + udp + data
        sec = int(wall)
        usec = int((wall - sec) * 1000000)
        self.pcap.write(struct.pack("<IIII", sec, usec, len(pkt), len(pkt)))
        self.pcap.write(pkt)
        self.pcap_packets += 1
        self.pcap_id += 1

    # ---- datagram ----------------------------------------------------------
    def handle(self, data, arrival, wall=None, src_addr=None):
        self.dgrams += 1
        self.bytes += len(data)
        if self.t0 is None:
            self.t0 = arrival

        if len(data) < HDR_LEN + CRC_LEN:
            self.bad_len += 1
            return
        magic, version, channels, frames, seq, window, t_ms, epoch, win_frames, chunk, chunks, _flags = HDR.unpack_from(data)

        if magic != MAGIC:
            self.bad_magic += 1
            return
        if version != VERSION:
            self.bad_version += 1
            return

        expect_len = HDR_LEN + frames * channels * 2 + CRC_LEN
        if len(data) != expect_len:
            self.bad_len += 1
            return

        crc_wire = struct.unpack_from("<I", data, len(data) - CRC_LEN)[0]
        crc_calc = zlib.crc32(data[:-CRC_LEN]) & 0xFFFFFFFF
        if crc_wire != crc_calc:
            self.crc_errors += 1
            return

        if not self.headers_written:
            self.write_headers(channels)
        if self.pcap and src_addr is not None:
            self.write_pcap(data, arrival if wall is None else wall, src_addr)

        # ---- sequence tracking
        if seq in self.seq_seen:
            self.dup += 1
            return
        self.seq_seen.add(seq)
        if self.seq_max < 0:
            self.seq_max = seq
        elif seq > self.seq_max:
            gap = seq - self.seq_max - 1
            if gap > 0:
                self.lost_dgrams += gap
                self.gap_events += 1
            self.seq_max = seq
        else:
            self.reordered += 1

        # keep the duplicate set bounded
        if len(self.seq_seen) > 8192:
            cut = self.seq_max - 4096
            self.seq_seen = {s for s in self.seq_seen if s > cut}

        # ---- window assembly
        if self.max_window > 0 and window == 0:
            # `acq start` again: window numbering restarted, seq did not
            self.flush_lost_windows(1 << 62)
            self.pending.clear()
            self.first_window = None
            self.max_window = -1
            self.restarts += 1

        if not self.window_frames:
            self.window_frames = win_frames
        if self.first_window is None:
            self.first_window = window
            self.max_window = window
            self.expected_windows += 1
        elif window > self.max_window:
            self.expected_windows += window - self.max_window
            self.max_window = window

        if window not in self.pending:
            self.pending[window] = {
                "chunks": {}, "frames": win_frames, "chunks_total": chunks,
                "epoch": epoch, "t_ms": t_ms,
            }
        state = self.pending[window]
        state["chunks"][chunk] = data[HDR_LEN:HDR_LEN + frames * channels * 2]

        if len(state["chunks"]) == state["chunks_total"]:
            self.complete_window(window, state, arrival)

    # ---- output ------------------------------------------------------------
    def progress(self, now):
        if self.quiet or now - self.last_progress < 1.0:
            return
        self.last_progress = now
        dt = max(1e-6, now - self.t0) if self.t0 else 1.0
        pct = 0.0 if self.dgrams == 0 else 100.0 * self.lost_dgrams / self.dgrams
        sys.stderr.write(
            f"\r{self.windows_done} windows  {self.dgrams} datagrams  "
            f"{self.bytes / dt / 1000.0:.1f} kB/s  lost {self.lost_dgrams} ({pct:.2f}%)  "
            f"crc {self.crc_errors}  reorder {self.reordered}  dup {self.dup}   ")
        sys.stderr.flush()

    def summary(self, elapsed):
        if self.t0 is not None:
            self.flush_lost_windows(1 << 62)
        dg_total = self.dgrams + self.lost_dgrams
        dg_loss = 0.0 if dg_total == 0 else 100.0 * self.lost_dgrams / dg_total
        expected_windows = self.expected_windows
        windows_lost = max(0, expected_windows - self.windows_done)
        frames_total = expected_windows * self.window_frames
        frames_lost = max(0, frames_total - self.frames_done)
        fr_loss = 0.0 if frames_total == 0 else 100.0 * frames_lost / frames_total
        print()
        print(f"duration        {elapsed:.1f} s")
        print(f"datagrams       {fmt_uint(self.dgrams)}  ({fmt_uint(self.bytes)} bytes, "
              f"{self.bytes / max(elapsed, 1e-6) / 1000.0:.1f} kB/s)")
        restarts = f", {self.restarts} stream restarts" if self.restarts else ""
        print(f"windows         {self.windows_done} complete / {expected_windows} expected, "
              f"{windows_lost} lost ({self.windows_incomplete} seen partial{restarts})")
        print(f"datagram loss   {self.lost_dgrams} / {dg_total}  ({dg_loss:.3f} %), "
              f"{self.gap_events} gaps")
        print(f"frame loss      {fmt_uint(frames_lost)} / {fmt_uint(frames_total)}  ({fr_loss:.3f} %)")
        if self.first_epoch:
            print(f"first epoch     {self.first_epoch} "
                  f"({time.strftime('%Y-%m-%d %H:%M:%S UTC', time.gmtime(self.first_epoch))})")
        print(f"reordered {self.reordered}, duplicate {self.dup}, "
              f"crc errors {self.crc_errors}, bad length {self.bad_len}, "
              f"bad magic {self.bad_magic}, bad version {self.bad_version}")
        if self.win_intervals:
            n = len(self.win_intervals)
            mean = sum(self.win_intervals) / n
            nominal = 1000.0 * 500.0 / self.rate_hz
            # jitter is the variation around the measured mean; the offset
            # from the nominal period is reported separately (clock/rate)
            dev = [abs(x - mean) for x in self.win_intervals]
            extra = (f" (decimated 1/{self.interval_decimation})"
                     if self.interval_decimation > 1 else "")
            print(f"window period   mean {mean:.2f} ms (nominal {nominal:.1f} ms), "
                  f"jitter mean {sum(dev) / n:.2f} ms, max {max(dev):.2f} ms{extra}")
        if self.windows_done and self.t0 is not None and elapsed > 0:
            print(f"rate            {self.windows_done / elapsed:.2f} windows/s")
        if self.pcap:
            print(f"pcap            {self.pcap_path}: {self.pcap_packets} packets")

    def close(self):
        for f in (self.csv, self.raw, self.pcap):
            if f:
                f.close()


def main():
    ap = argparse.ArgumentParser(description="NUCLEO-H753ZI TEL1 telemetry receiver")
    ap.add_argument("--bind", default="0.0.0.0")
    ap.add_argument("--port", type=int, default=5005)
    ap.add_argument("--duration", type=float, default=0.0, help="seconds; 0 = until Ctrl-C")
    ap.add_argument("--csv", help="per-window statistics CSV")
    ap.add_argument("--raw", help="per-frame samples CSV (large)")
    ap.add_argument("--pcap", help="write the received datagrams as pcap (Wireshark)")
    ap.add_argument("--rate", type=float, default=10000.0, help="acquisition rate in Hz")
    ap.add_argument("--quiet", action="store_true", help="no 1 s progress line")
    args = ap.parse_args()

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    sock.bind((args.bind, args.port))
    sock.settimeout(0.2)

    rx = Receiver(args.csv, args.raw, args.pcap, args.port, args.rate, args.quiet)
    start = time.monotonic()
    deadline = start + args.duration if args.duration > 0 else None

    print(f"listening on {args.bind}:{args.port} (Ctrl-C to stop)")
    try:
        while deadline is None or time.monotonic() < deadline:
            try:
                data, addr = sock.recvfrom(2048)
            except socket.timeout:
                continue
            now = time.monotonic()
            if rx.pcap and rx.local_ip is None:
                rx.local_ip = local_ip_for(addr)
            rx.handle(data, now, time.time(), addr)
            rx.progress(now)
    except KeyboardInterrupt:
        pass
    finally:
        sock.close()
        rx.summary(time.monotonic() - start)
        rx.close()


if __name__ == "__main__":
    main()
