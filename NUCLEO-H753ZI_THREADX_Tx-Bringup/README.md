# NUCLEO-H753ZI ThreadX bring-up（阶段 2）

USB 数据记录仪移植的**第 2 步**：让 ThreadX 6.4 内核在 STM32H753 的 Cortex-M7 上跑起来，
并确认后续阶段要依赖的几件事都成立。

## 这条工程证明了什么

| 检查项 | 结论 |
|---|---|
| ThreadX 内核 + 调度器 | 3 个线程按优先级抢占运行 |
| SysTick 归 ThreadX | 100 Hz tick，`tx_time_get()` 与真实时间一致 |
| HAL 时基独立 | TIM2 上 1 kHz，`HAL_GetTick()` 与 ThreadX 时间**逐毫秒吻合** |
| 线程间互斥 | 控制台用 `tx_mutex` 串行化，输出不交错 |
| 控制台 | USART3 / PD8+PD9 = ST-LINK VCP，115200 |
| 观察手段 | 串口 + SWD 变量双通道 |

## 中间件来源（CubeH7 仓库里没有）

`/mnt/study/mcu_fw/STM32CubeH7`（含其自带 zip、全部 41069 个文件）**不含**
ThreadX / FileX / LevelX / USBX —— 全树搜索 0 命中，`Middlewares` 下只有
FatFs、FreeRTOS、LwIP、mbedTLS、OpenAMP 和 ST 的 USB/Audio 库。

这三个是 Azure RTOS（微软许可），只随官网下载的 `STM32Cube_FW_H7` 完整包发布。
本工程改用本机已有的 `STM32Cube_FW_H5_V1.7.0` 里的中间件——它的
`threadx/ports/` 下**带 `cortex_m7`**：

```
Middlewares/ST/threadx/ports/cortex_m7/gnu/src/   ← 10 个 .S（调度、上下文、中断控制）
Middlewares/ST/threadx/ports/cortex_m7/gnu/inc/tx_port.h
```

ThreadX / FileX / LevelX 版本均为 **6.4.0**，后面接 FileX、USBX 时同样来自这里。

Makefile 里可用 `make CUBE_H5=...` 覆盖路径。

## 实测结果（2026-12-10，本板）

串口（真实墙钟，5 行 / 5 秒）：

```
[  3010 ms] worker=302 led=7 hal_tick=3010
[  4010 ms] worker=402 led=9 hal_tick=4010
[  5010 ms] worker=502 led=11 hal_tick=5010
[  6010 ms] worker=602 led=13 hal_tick=6010
[  7010 ms] worker=702 led=15 hal_tick=7010
```

SWD 读数：

| 变量 | 读数 | 判读 |
|---|---|---|
| `tx_dbg_tick_cycles` | **400,028** | TIM2 周期 = 1 ms（400 MHz 下 400,000 周期）|
| `tx_dbg_tick_count` | 3,135（≈3.1 s）| 1 kHz |
| `tx_dbg_worker_loops` | 302 @ 3010 ms | `tx_thread_sleep(1)` = 10 ms ✓ |
| `tx_dbg_led_toggles` | 7 @ 3010 ms | `tx_thread_sleep(50)` = 500 ms ✓ |
| `hal_tick` vs ThreadX ms | 3010 == 3010 | 两个时基完全一致 |

三个线程（优先级 10 / 12 / 20）都在跑，`__WFI` 空闲时 PC 落在
`__tx_ts_wait`（`tx_thread_schedule.S`），说明没有线程可跑时正确进入低功耗等待。

## 踩到的两个坑

### 1. HAL tick 放在最低中断优先级会被"饿死"到 100 Hz

最初把 HAL 时基放 TIM6，用 ST 默认的 `TICK_INT_PRIORITY = 0x0F`（最低级），结果：

```
hal_tick 每 1000 ms 只涨 103     ← 应该涨 1000
TIM6 周期 = 4,000,000 周期 = 10 ms  ← 应该是 1 ms
TIM6 SR = 0x1（UIF 一直挂着），NVIC ISPR 置位、IABR 为 0  ← 中断挂着没被进入
```

排查过程（值得记录，因为每一步都排除了一个错误假设）：

1. 怀疑分频算错 → 读回 `PSC=1999`、`ARR=99`，`CR1.CEN=1`，都对。
2. 怀疑定时器时钟 → 让**空闲的 TIM7** 以 `PSC=19999` 自由运行，用已校准的
   ThreadX 秒去读计数：**10,000 counts/s ⇒ TIM 内核时钟正好 200 MHz**，分频数学没问题。
3. 换 TIM6 → TIM2，现象完全一样，排除单个外设问题。
4. 扫中断优先级：**8 / 12 都正常（1 kHz），只有 15 被压到 100 Hz**。

根因：ThreadX 的 Cortex-M7 端口把 **PendSV 放在最低优先级 15**
（`SHPR3 = 0x40FF0000`，即 SysTick=level 4、PendSV=level 15），而它的调度切换全靠
PendSV。HAL tick 一旦同处 level 15，就只能跟在 PendSV 后面被顺带服务，实际退化到
每个 ThreadX tick 一次。

**规则（后续所有外设中断都适用）**：本工程的 ThreadX 端口占用了 NVIC 最低级，
应用/HAL 中断不要用 `0x0F`。HAL tick 用 `0x0C`，其余外设按需取 5–12。

### 2. Cortex-M7 的 FPU 必须显式打开

`-mfpu=fpv5-d16 -mfloat-abi=hard` 编出来的代码里有 VFP 指令，但 ST 的
`SystemInit()` 和 `HAL_Init()` 在 H7 上都不碰 `CPACR`。参考的 H563ZI 工程是
Cortex-M33 模板，也没有这一段。现在在 `tx_initialize_low_level.S` 里补上：

```asm
LDR r0, =0xE000ED88      @ CPACR
LDR r1, [r0]
ORR r1, r1, #(0xF << 20) @ CP10/CP11 full access
STR r1, [r0]
DSB
ISB
```

`tx_initialize_low_level.S` 本身也需要重写：H5 包只提供 `tx_thread_*.S`，
`tx_initialize_low_level.S` 由工程自己提供（CubeMX 生成）。本工程这份是由
Azure RTOS 的 Cortex-M33 GNU 模板改写而来，去掉了 CMSE/TrustZone 相关部分。

## 观测方式

```bash
make            # → build/tx_bringup.elf
make flash
make symbols    # 确认 HAL_MspInit 是 'T'，_tx_initialize_low_level 已链接

# 串口（ST-LINK VCP）
stty -F /dev/ttyACM0 115200 raw -echo && cat /dev/ttyACM0

# 或者不用串口，直接读 RAM
arm-none-eabi-nm -n build/tx_bringup.elf | grep ' tx_dbg_'
openocd -f openocd/st_nucleo_h7.cfg \
  -c "reset_config srst_only connect_assert_srst; adapter speed 50; init; reset run; sleep 3000; halt" \
  -c "echo [format 'tick_cycles=%d worker=%d' [mrw 0x2400137c] [mrw 0x24001368]]" \
  -c "resume; exit"
```

## 文件职责

| 文件 | 作用 |
|---|---|
| `Core/Src/tx_initialize_low_level.S` | M7 版端口：VTOR、DWT、SysTick、异常优先级、FPU |
| `Core/Src/stm32h7xx_hal_timebase_tim.c` | HAL 时基跑在 TIM2，把 SysTick 让给 ThreadX |
| `Core/Src/main.c` | 三个线程、控制台、`tx_dbg_*` 观测变量 |
| `Core/Inc/tx_user.h` | 100 Hz tick、32 优先级、栈检查 |
| `Core/Inc/stm32h7xx_hal_conf.h` | `TICK_INT_PRIORITY = 0x0C`（见坑 1）|

## 下一步

阶段 3：把阶段 1 的采集链路搬进 `sampler` 线程，接上 FileX + LevelX（RAM 盘）
写 CSV，并把 `app_log` / `app_console` 那套命令框架移植过来。
