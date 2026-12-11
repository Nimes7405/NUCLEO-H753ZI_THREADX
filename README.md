# NUCLEO-H753ZI ThreadX applications

ThreadX 6.4 applications for the NUCLEO-H753ZI (STM32H753ZI, Cortex-M7).
They exist because the NUCLEO-H563ZI data-logger project stalled on two
hardware faults, so the same work was rebuilt on a board that could be
measured end to end. Each directory is a verified stage, not a rewrite.

| Application | What it proves |
| --- | --- |
| `NUCLEO-H753ZI_THREADX_Tx-Bringup` | ThreadX runs on the M7 with the HAL tick moved off SysTick (the port owns it), three threads and a USART3 console. |
| `NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog` | The full logger: 4 ADC channels at 10 kHz into 500-frame window records, CSV on a LevelX RAM disk or the SPI microSD, RTC timestamps, IWDG supervision with per-thread heartbeats and stack canaries, a CDC-ACM console on OTG_FS, and the card exported to the host as a read-only mass-storage LUN. |

Measured on the board: 19.8 windows/s on 4 channels, zero drops and zero
media errors over 20 s runs, and the CSV stays readable through the USB mount
while acquisition keeps writing.

Both projects build with a hand-written Makefile against a local
STM32CubeH7 checkout (HAL) plus the STM32CubeH5 package (ThreadX, FileX,
LevelX and USBX live there, not in the H7 repository):

```
make CUBE_H7=/path/to/STM32CubeH7 CUBE_H5=/path/to/STM32Cube_FW_H5_Vx.y.z
make flash        # OpenOCD + ST-LINK
```

The pitfalls that cost the most time are recorded in
`NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog/README.md`, with the register evidence
behind each one.
