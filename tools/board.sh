#!/usr/bin/env bash
# The whole NUCLEO-H753ZI loop in one command, so a debugging turn costs one
# tool call instead of six:
#
#   tools/board.sh build  [proj]   make -j8, warnings from our own files only
#   tools/board.sh flash  [proj]   program + verify through the on-board ST-LINK
#   tools/board.sh run    [proj]   release the core (a plain `make flash` leaves it halted)
#   tools/board.sh serial [secs]   print the USART3 console for N seconds (default 5)
#   tools/board.sh ping   [ip]     ping the board (default 192.168.1.220)
#   tools/board.sh udp    [ip]     UDP echo probe on port 7
#   tools/board.sh all    [proj]   build, flash, run, wait, console, ping, udp
#
# Overrides: PROJ=... BOARD_IP=... PORT=/dev/ttyACM0 WAIT=12
set -u

REPO=$(cd "$(dirname "$0")/.." && pwd)
PROJ=${PROJ:-$REPO/NUCLEO-H753ZI_THREADX_Tx-NetXDuo}
BOARD_IP=${BOARD_IP:-192.168.1.220}
PORT=${PORT:-/dev/ttyACM0}
OPENOCD=${OPENOCD:-/usr/local/bin/openocd}

# One OpenOCD command string against the project's cfg. Note: halting the
# running core times out on this ST-LINK, and `program ... reset exit` leaves
# the core stopped - hence the separate `run` step.
ocd() {
  "$OPENOCD" -f "$PROJ/openocd/st_nucleo_h7.cfg" \
    -c "reset_config srst_only connect_assert_srst; adapter speed 50; init; $1" 2>&1
}

cmd_build() {
  local out
  out=$(make -C "$PROJ" -j8 2>&1) || { printf '%s\n' "$out" | tail -30; return 1; }
  printf '%s\n' "$out" | grep -E '^(Core|/mnt).*(warning|error)' \
    | grep -v 'unused parameter\|sign-compare' | head -10
  printf '%s\n' "$out" | tail -2
}

cmd_flash() {
  local out
  out=$(make -C "$PROJ" flash 2>&1) || { printf '%s\n' "$out" | tail -20; return 1; }
  printf '%s\n' "$out" | grep -E 'Verified|Programming Finished' || printf '%s\n' "$out" | tail -3
}

cmd_run() {
  ocd "reset run; shutdown" | grep -E '^Error' | grep -v 'read_memory\|examine-end' || true
  echo "core released"
}

cmd_serial() {
  python3 - "$PORT" "${1:-5}" <<'PY'
import os, sys, time, select, termios
port, dur = sys.argv[1], float(sys.argv[2])
fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
a = termios.tcgetattr(fd)
a[0] = a[1] = a[3] = 0
a[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
a[4] = a[5] = termios.B115200
a[6][termios.VMIN] = a[6][termios.VTIME] = 0
termios.tcsetattr(fd, termios.TCSANOW, a)
while select.select([fd], [], [], 0.1)[0]:
    os.read(fd, 65536)                      # drop whatever is still buffered
end = time.time() + dur
while time.time() < end:
    if select.select([fd], [], [], 0.2)[0]:
        d = os.read(fd, 65536)
        if d:
            sys.stdout.write(d.decode("utf-8", "replace"))
sys.stdout.flush()
os.close(fd)
PY
}

cmd_ping() { ping -c 4 -W 2 "${1:-$BOARD_IP}" 2>&1 | tail -3; }

cmd_udp() {
  python3 - "${1:-$BOARD_IP}" <<'PY'
import socket, sys
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(2.0)
for payload in (b"h753zi", b"x" * 64, b"A" * 1000):
    s.sendto(payload, (sys.argv[1], 7))
    try:
        d, _ = s.recvfrom(2048)
        print(f"udp echo {len(payload):4d} B -> {len(d):4d} B, match={d == payload}")
    except socket.timeout:
        print(f"udp echo {len(payload):4d} B -> timeout")
PY
}

cmd_all() {
  cmd_build || return 1
  cmd_flash || return 1
  cmd_run
  echo "waiting ${WAIT:-12} s for the PHY link and the stack ..."
  sleep "${WAIT:-12}"
  echo "---- console ----"; cmd_serial 3
  echo "---- ping ----";    cmd_ping
  echo "---- udp ----";     cmd_udp
}

case "${1:-}" in
  build)  shift; cmd_build ;;
  flash)  shift; cmd_flash ;;
  run)    shift; cmd_run ;;
  serial) shift; cmd_serial "${1:-5}" ;;
  ping)   shift; cmd_ping "${1:-$BOARD_IP}" ;;
  udp)    shift; cmd_udp "${1:-$BOARD_IP}" ;;
  all)    shift; cmd_all ;;
  *)      sed -n '2,16p' "$0"; exit 2 ;;
esac
