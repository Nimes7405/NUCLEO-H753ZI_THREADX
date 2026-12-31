# NUCLEO-H753ZI applications

This work exists because the NUCLEO-H563ZI data-logger project stalled on two
hardware faults: every external analog channel read the same ~1.2 V regardless
of what was connected, and the user USB-C port never answered on D+/D-. Neither
is fixable in software, so the project moved to a NUCLEO-H753ZI that could be
measured end to end. Every directory here is a verified stage rather than a
rewrite: the three bare-metal probes first clear the board, then the RTOS
applications build the logger on top of them.

## Bare-metal probes

| Directory | Question it answers | Measured |
| --- | --- | --- |
| `NUCLEO-H753ZI_ADC-Probe` | Does this board share the H563ZI's dead external analog path? | No: DAC1_OUT1 strapped to ADC1_INP18 as a same-pad loopback sweeps 64509 of 65535 codes (98.4%), VDDA 3245 mV from VREFINT |
| `NUCLEO-H753ZI_ACQ-Probe` | How is the H5 acquisition chain rebuilt without GPDMA linked-list nodes and TrustZone? | TIM3 TRGO -> ADC1 five-rank scan -> DMA1_Stream1 circular: 50495 samples/s, 10082 frames/s against a 10 kHz target (0.8% error), zero ring drops |
| `NUCLEO-H753ZI_LED-Blink` | How are the user button and LED actually wired? | USER B1 (PC13) is active-high on this board, so pull-down plus rising-edge EXTI toggles LD1 (PB0) from a WFI loop |
| `NUCLEO-H753ZI_CRYP-Probe` | Do CRYP (AES), HASH (SHA-256/SHA-1/HMAC) and RNG work on this chip, what byte order does the CRYP HAL want, and how fast are they? | 13/13 KAT pass; a raw byte stream (13-byte TLS AAD) needs `DataType=CRYP_BYTE_SWAP` with byte width units while key/ICB stay big-endian words; AES-GCM 86.6 Mbit/s (enc = dec), AES-CTR 91.0 Mbit/s, SHA-256 431 Mbit/s, RNG ~1.9-2.0 M words/s (HSI48, no seed/clock errors) |

## ThreadX applications

| Directory | What it proves |
| --- | --- |
| `NUCLEO-H753ZI_THREADX_Tx-Bringup` | ThreadX 6.4 on the Cortex-M7 with the HAL tick moved off SysTick (the port owns it), three threads and a USART3 console |
| `NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog` | The full logger: 4 ADC channels at 10 kHz into 500-frame window records, CSV on a LevelX RAM disk or the SPI microSD, RTC timestamps, IWDG supervision with per-thread heartbeats and stack canaries, a CDC-ACM console on OTG_FS, and the card exported to the host as a read-only mass-storage LUN |
| `NUCLEO-H753ZI_THREADX_Tx-Acq-AutoLog` | Same logger plus host-free operation: a short press on USER (B1) starts a one-hour capture to the microSD card, another press stops early, the timer stops it automatically, and `LOGnnnn.CSV` numbering continues from what is already on the card across power cycles |
| `NUCLEO-H753ZI_THREADX_Tx-NetXDuo` | Ethernet: RMII + LAN8742A (MDIO id `0x0007c131`) with NetXDuo 6.1 on the ST MAC driver, static `192.168.1.220/24`, answers ping at 0.13 ms and echoes UDP on port 7; currently direct-connected to the PC, with the D-cache/MPU trap and the router-side reset-receive window written up in its README |
| `NUCLEO-H753ZI_THREADX_Tx-NetTools` | Same NetXDuo stack plus a USART3 `net` console: `net status` (IP/link transition counts/IP/UDP/ICMP/ARP counters/packet-pool free/per-thread stack high-water), `net link`, `net ping A.B.C.D` from the board, and a link-status event path so a cable pull shows up in the IP layer; 6 cable flaps recovered, ping 5/5 and UDP echo 3/3 after the router's 15 s window |
| `NUCLEO-H753ZI_THREADX_Tx-Telemetry` | The acquisition chain feeding NetXDuo: 4 ADC channels at 10 kHz into 500-frame raw-sample windows (zero copy through a 16-slot ring in D2 SRAM), streamed over UDP as three TEL1 datagrams per window (seq/window/chunk + CRC32) to `192.168.1.3:5005`; `tools/telemetry_rx.py` verifies CRC, reports seq gaps/reorder/jitter and writes window or per-frame CSV; 5-minute soak 0 of 18 094 datagrams lost at 82.6 kB/s, 20.1 windows/s |
| `NUCLEO-H753ZI_THREADX_Tx-StoreForward` | Route 1 P3: Telemetry plus FileX/SPI microSD, Flash parameter NVM (EEPROM emulation in bank 2 sectors 6/7 with CRC + sequence), RTC Unix timestamps in the TEL1 `epoch` field, and store-and-forward: windows go to 4 KiB `SFBnnnnn.BIN` records while the link is down and replay in order after the link and ARP path are verified; 5 s and ~60 s link outages replayed with 0 datagram loss / 0 gaps at the PC (2 145 windows / 6 435 datagrams over a 4 MB rotation soak), NVM persisted across resets, `nvm reset` erases both sectors |
| `NUCLEO-H753ZI_THREADX_Tx-TelemetryRel` | Route 1 P4: Tx-StoreForward plus `-O2` default build with `ver` (git hash/UTC/opt), NetXDuo TCP 5006 sink/source throughput benchmark (`tools/tcp_bench.py`), ping-gated NVM autostart, IWDG with 9 thread heartbeats + stack canaries, reset-cause/fault records in RTC backup registers and `FAULT.LOG` on SD (`wdg`/`fault`), and 24 h-capable `tools/soak.py` / `tools/link_flap_test.py`; TCP 94.5–94.8 Mbit/s both directions (32 MiB × 2, 0 data errors), 10 min soak 12 085 windows / 36 255 datagrams with 0 loss / 0 gaps / 20.09 win/s, 5-flap store-and-forward replay 0 loss / 0 gaps, IWDG stall and injected UsageFault persisted through reset; dual-bank Flash map (768 KB image slot in sectors 0..5, NVM in sectors 6/7 of both banks, NVM scan across both banks, write to logical bank 2 only) plus `swap [status|on|off]` and a verified SWAP_BANK round trip with the NVM preserved across the flip |
| `NUCLEO-H753ZI_THREADX_Tx-TlsNode` | Route 2 P2: Tx-NetTools plus mbedTLS 2.16.2 with CRYP/HASH hardware alt drivers (`CRYP_BYTE_SWAP` byte-stream path), RNG entropy on HSI48, a 128 KB static mbedTLS heap and the two server thread stacks in D2 SRAM, a TLS 1.2 server on TCP 8443 (self-signed ECDSA P-256 cert, NetXDuo TCP socket bio, line protocol `ping/stat/echo/stream/uplink/quit`) and a DTLS 1.2 server on UDP 8444 (datagram bio, timer callbacks, `ping/stat/echo/quit`), one crypto session at a time behind a TX_MUTEX, console `tls`/`dtls`/`crypto selftest`/`crypto heap`, and `tools/tls_client.py`; 13/13 mbedTLS module self-tests pass, 100/100 handshakes (mean 292 ms), AES-GCM TLS payload 28.1–28.6 Mbit/s board→PC / 24.5–25.0 Mbit/s PC→board, 10/10 DTLS sessions (286–295 ms handshake) |
| `NUCLEO-H753ZI_THREADX_Tx-TelemetryRel_Basic` | Snapshot of `Tx-TelemetryRel` as committed in `f068a82` (before the dual-bank Flash map / NVM relocation / `swap` command), kept alongside the updated project for step-by-step study; only the build identity differs (`TARGET=telemetryrel_basic`, `APP_FW_NAME="Tx-TelemetryRel_Basic"`), builds to text 156 112 / data 500 / bss 202 592 |

Measured on the board: 19.8 windows/s on 4 channels, zero drops and zero media
errors over 20 s runs, and the CSV stays readable through the USB mount while
acquisition keeps writing.

The NetXDuo projects (and `Tx-StoreForward`, which also uses FileX) need the H5
package as well (its `netxduo`/`filex` middleware plus the LAN8742 BSP
component); `ping -c 5 192.168.1.220` from the development PC answers 5/5.

The next-stage development plan, built around the compatible
`STM32CubeH7/Projects/NUCLEO-H743ZI` examples and the H743I-EVAL crypto/security
references, is in [Application_note.md](./Application_note.md).

## Building

Hand-written Makefiles, no CubeMX or CubeIDE project files. The HAL comes from a
local STM32CubeH7 checkout; ThreadX, FileX, LevelX, USBX and NetXDuo are not in
the H7 repository and come from the STM32CubeH5 package.

```
make CUBE_H7=/path/to/STM32CubeH7 CUBE_H5=/path/to/STM32Cube_FW_H5_Vx.y.z
make flash        # OpenOCD + on-board ST-LINK-V3E
```

`tools/board.sh` wraps the whole loop in one command so a debugging turn costs a
single shell call instead of six:

```
tools/board.sh all        # build, flash, run, wait, console, ping, udp
tools/board.sh flash      # program + verify
tools/board.sh run        # release the core - `make flash` leaves it halted
tools/board.sh serial 5   # print the USART3 console for 5 s
tools/board.sh ping       # 192.168.1.220
tools/board.sh udp        # UDP echo on port 7
```

`tools/console.py [port]` is an interactive USART3 console (default
`/dev/ttyACM0`, 115200 8N1, Ctrl-X to exit). The firmware does not echo typed
characters, so a raw `busybox microcom` looks dead until Enter; this wrapper
maps Enter to CR and echoes locally. `--no-echo` turns the local echo off and
Ctrl-E toggles it at runtime.

See [tools/README.md](./tools/README.md) for the build/flash/console usage
quick reference.

P4 also adds `tools/tcp_bench.py`, `tools/soak.py` and `tools/link_flap_test.py`
(see `tools/README.md`); `tools/telemetry_rx.py` keeps its jitter sample bounded
for 24 h runs.

The probes need only `CUBE_H7`. Each project's own README records its measured
values and the traps behind them; the richest one is
`NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog/README.md`, which covers the encoded ADC
rank constants, ThreadX owning NVIC level 15, `HAL_RCCEx_PeriphCLKConfig`
reprogramming PLL2 and killing the ADC clock, USBX string frameworks, and the
USB endpoint and IAD constraints.
