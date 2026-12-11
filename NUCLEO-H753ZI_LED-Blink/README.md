# NUCLEO-H753ZI 按键控制 LED（HAL + Makefile，无 CubeMX / CubeIDE）

按一次 USER 按键（B1/PC13），**LD1（绿，PB0）翻转一次**；CPU 运行在 **400 MHz**，
平时停留在 `__WFI()`，由 EXTI13 **上升沿（高电平有效）**中断唤醒。
纯手写 Makefile 构建，HAL 源码直接引用 `/mnt/study/mcu_fw/STM32CubeH7`，不做本地拷贝。

## 硬件事实（UM2407 Rev 6 §7.6.1）

| LED | 颜色 | 引脚 | 备注 |
|---|---|---|---|
| LD1 | 绿 | **PB0** | SB39 ON、SB47 OFF（默认）；SB47 ON 时改接 PA5 |
| LD2 | 黄 | PE1 | |
| LD3 | 红 | PB14 | |

均为**高电平点亮**。USER 按键 B1 = **PC13**（SB51 ON / SB58 OFF，tamper 支持；SB58 ON 时改接 PA0 的 wake-up 支持），
> 此板此前实测为高电平有效：PC13 内部下拉时空闲为低，按下变高。
> 因此使用内部下拉 + 上升沿。LD1 启动时默认熄灭，不会自行闪烁；
> 按键中断每触发一次才翻转 LD1。
HSE = **8 MHz**，来源为 ST-LINK MCO（默认接 PF0/PH0-OSC_IN）。

## 目录结构

```
NUCLEO-H753ZI_LED-Blink/
├── Makefile                  # build / flash / size / symbols / clean
├── STM32H753ZITX_FLASH.ld    # ROM 2M @0x08000000，RAM = AXI SRAM 512K @0x24000000
├── startup/
│   └── startup_stm32h753xx.s # 取自 CMSIS Device Templates/gcc
├── Core/
│   ├── Inc/ main.h, stm32h7xx_hal_conf.h（仅启用 8 个 HAL 模块）, stm32h7xx_it.h
│   └── Src/ main.c, stm32h7xx_it.c, stm32h7xx_hal_msp.c, system_stm32h7xx.c
├── openocd/st_nucleo_h7.cfg  # ST-LINK + target/stm32h7x_dual_bank（H743/753 双 bank）
└── .vscode/ tasks.json, launch.json
```

## 构建与烧写

```bash
make            # → build/led_blink.elf + .bin
make flash      # OpenOCD 烧写并复位
make size       # 段大小
make symbols    # 检查 HAL_MspInit 是 'T' 而不是 'W'
make clean
```

工具链：`/opt/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi`（可用 `make TOOLCHAIN=...` 覆盖）
Cube 包：`/mnt/study/mcu_fw/STM32CubeH7`（可用 `make CUBE=...` 覆盖）

VS Code：`Ctrl+Shift+B` 构建，任务面板有 Flash / Size；F5 用 cortex-debug 调试。

## 时钟：400 MHz（PLL1 from HSE 8 MHz）

参数与 ST 官方 `Projects/NUCLEO-H743ZI/Examples/PWR/PWR_VOS0_480MHZ` 的 **400 MHz 分支**一致：

| 项目 | 值 |
|---|---|
| 时钟源 | HSE 8 MHz（ST-LINK MCO，`RCC_HSE_BYPASS`）|
| PLL1 | M=4（VCO 输入 2 MHz）→ N=400（VCO 800 MHz）→ P=2 |
| **SYSCLK / CPU** | **400 MHz**（D1CPRE = /1，VOS1）|
| **AXI / AHB** | **200 MHz**（HPRE = /2）|
| APB1/2/3/4 | 100 MHz（各自 /2）|
| PLL1Q / PLL1R | 200 MHz / 400 MHz |
| Flash | **2 WS**（VOS1 @ 200 MHz AXI）|
| 电压档 | VOS1（H7 编码：`PWR_D3CR.VOS = 0b11`）|

> ⚠️ **H743/753 的 AXI/AHB 域上限是 200 MHz**（CPU 才是 400/480 MHz），
> 所以 AHB 必须 /2。把 `AHBCLKDivider` 改成 /1 会超频 AXI，属于超出数据手册的用法。

烧写后回读寄存器实测（OpenOCD `mrw`）：

```
RCC_CFGR      = 0x0000001b   SW=3 SWS=3   -> SYSCLK = PLL1
RCC_PLL1DIVR  = 0x0103038f   N=400 P=2 Q=4 R=2  -> VCO 800 MHz, SYSCLK 400 MHz
RCC_D1CFGR    = 0x00000048   HPRE=8(/2) D1PPRE=4(/2) D1CPRE=0(/1)
RCC_D2CFGR    = 0x00000440   D2PPRE1/2 = /2
RCC_D3CFGR    = 0x00000040   D3PPRE = /2
FLASH_ACR     = 0x00000032   LATENCY=2 WS, WRHIGHFREQ=3(复位默认)
PWR_D3CR      = 0x0000e000   VOS=0b11(SCALE1), VOSRDY=1
```

**延时精度复核**：以 100 ms 间隔采样 `GPIOB_ODR` 13 次，明暗各持续 **5 个采样点**（≈500 ms）：

```
00 0x00000000   03 0x00000001   06 0x00000001   09 0x00000000   12 0x00000001
01 0x00000000   04 0x00000001   07 0x00000000   10 0x00000000
02 0x00000001   05 0x00000001   08 0x00000000   11 0x00000000
```

这同时证明了 SysTick 已被正确重装：`HAL_RCC_ClockConfig()` 在末尾会重算
`SystemCoreClock` 并调用 `HAL_InitTick()`（见 `stm32h7xx_hal_rcc.c`）。
如果没重装，SysTick 会沿用 64 MHz 的装载值，`HAL_Delay(500)` 实际要 3.1 s，上表不会出现 5 连。

代码里还加了 `SystemCoreClock != 400000000UL → Error_Handler()` 兜底，时钟没到位就停住而不是静默跑错频率。

> `WRHIGHFREQ` 保持复位默认值（0b11），与 ST 官方 400 MHz 示例一致——它只影响 Flash
> **编程**时序，且 HAL 的 `HAL_RCC_ClockConfig()` 不修改它。

### ⚠️ 改 VOS 前的强制前置条件（RM0433 §6.4.1）

最初直接照抄 ST 示例的 `__HAL_PWR_VOLTAGESCALING_CONFIG(...)` + 等 `VOSRDY`，
结果**部分启动下会永久卡死**。手册 §6.4.1「System supply startup」第 5 步写得很清楚：

> 软件必须先编程 `PWR_CR3` 的供电配置，然后检查 `ACTVOSRDY`；
> 在 `ACTVOSRDY = 0` 期间器件处于 **Run\* 模式**，此时
> **不允许写 RAM，也不允许修改 VOS**。

正确顺序（本工程已实现）：

```c
HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY);                  /* 1. 配供电 */
while (!ACTVOSRDY) { ...超时... }                        /* 2. 等电压有效 */
__HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);  /* 3. 才能改 VOS */
while (!VOSRDY) { ...超时... }
```

**所有等待都带 100 ms 超时**，失败就 `return` 停在 64 MHz HSI，并写入
`clock_status`（0=成功；1..6=失败原因），板子不会变砖、仍可用 OpenOCD 读出来。

```bash
# 读时钟初始化结果
openocd -f openocd/st_nucleo_h7.cfg \
  -c "init" -c "echo [format 'clock_status=%d' [mrw 0x24000034]]" -c "exit"
```



## 按键中断：EXTI13 控制 LED

| 项目 | 值 |
|---|---|
| 引脚 | PC13，`GPIO_MODE_IT_RISING` + 内部**下拉**（高电平有效）|
| EXTI | 线 13（EXTI 基址 **0x5800_0000**，已用 RM0433 核对；不是常见的 0x5800_4C00）|
| NVIC | `EXTI15_10_IRQn`（IRQ 40），抢占优先级 5 |
| 去抖 | 中断内 `HAL_GetTick()` 差值 < 50 ms 直接丢弃 |
| 主循环 | `__WFI()`（SysTick 仍每 1 ms 唤醒一次以维持 HAL tick）|

流程：B1 按下 → PC13 **上升沿** → `EXTI15_10_IRQHandler()` →
`HAL_GPIO_EXTI_IRQHandler(BUTTON1_PIN)`（自动清 PR）→ HAL 回调
`HAL_GPIO_EXTI_Callback()`（main.c 中的强定义）→ 去抖 → `HAL_GPIO_TogglePin(LD1)`。

**为什么用单边沿而不是双边沿**：机械按键抖动会在几毫秒内产生多个边沿，
只认「按下沿」+ 时间去抖，等效于「按一次算一次」；若用双边沿，按一次会翻转两次
（按下 + 松开），净效果为零。

> **排障记录**：内部下拉测试观察到 PC13 按下时变高；故当前恢复为已实测有效的
> 高电平触发配置。若按键仍无反应，检查 SB51/SB58 是否把 B1 接到 PC13 或 PA0。

### 实测（OpenOCD 软件触发 EXTI，等价于按下）

| 检查 | 结果 |
|---|---|
| `EXTI_IMR1` | `0xffc02000` → bit13 已使能 |
| `EXTI_RTSR1` | bit13 置位 → 仅上升沿 |
| `GPIOC_IDR` | 下拉配置下，未按下读 0；按下为 1 |
| 触发 1 次 | ODR `0 → 1`，`EXTI_PR1 = 0`（证明 ISR 已清挂起）|
| 触发 2 / 3 次 | ODR `1 → 0 → 1` |
| 10 ms 内连续触发两次 | 只翻转**一次**（去抖生效）|
| 本次烧写后软件触发 | `clock_status=0`，`button_press_count: 0 → 1`，PB0 `0 → 1` |

软件触发方式（无需真的按键）：
```bash
cat > /tmp/btn.tcl <<'TCL'
init
mww 0x58000008 0x00002000      ;# EXTI_SWIER1 bit13 = 软件置位 EXTI13
sleep 120
echo [format "ODR=0x%08x" [mrw 0x58020414]]
mww 0x58000008 0x00000000
exit
TCL
openocd -f openocd/st_nucleo_h7.cfg -f /tmp/btn.tcl
```

## 踩到的两个 H7 专有坑（已在代码里规避）

1. **H7 没有 PWR 时钟门控**。H5 的 `HAL_MspInit()` 里那句 `__HAL_RCC_PWR_CLK_ENABLE()`
   在 H7 会直接编译失败（`stm32h7xx_hal_rcc.h` 里不存在该宏，`RCC_APB4ENR` 也没有 PWREN 位）。
   H7 官方模板的 `HAL_MspInit()` 是空的，本工程只保留 `__HAL_RCC_SYSCFG_CLK_ENABLE()`。
2. **`stm32h7xx_hal_msp.c` 必须在 SRCS 里**，否则链接器会选 HAL 的 `__weak` 空实现，
   编译烧写全都正常，但外设时钟永远不使能（见 `make symbols`：应为 `T` 不是 `W`）。

## 实测记录（2026-12-09）

```
make symbols
080008b8 T HAL_GPIO_Init
08000408 T HAL_MspInit        ← 非 weak
080005fc W HAL_InitTick       ← HAL 允许用户覆盖，正常
```

烧写：`Device: STM32H74x/75x`，`flash size probed value 2048k`，双 bank，`Verified OK`。

不停机采样 GPIOB_ODR（OpenOCD `mrw 0x58020414`，间接证明 LED 在闪）：

| 时刻 | GPIOB_ODR | PB0 |
|---|---|---|
| t0 | `0x00000000` | 灭 |
| t1 | `0x00000001` | 亮 |
| t2 | `0x00000001` | 亮 |
| t3 | `0x00000000` | 灭 |

### 按键实测（板上按键：下拉 + 上升沿）

| 检查 | 结果 |
|---|---|
| `clock_status` | 0（400 MHz 成功）连续 3 次复位稳定 |
| 空闲 `PC13` | 0（内部下拉，符合「按下接 VDD」）|
| 连按 3 次 | `pc_high = 1771` 采样点、`button_press_count = 10` |
| 用户确认 | **每次按下 LD1 亮/灭正常切换** |
| `EXTI_RTSR1` | bit13 置位（仅上升沿）|

```bash
# 读按键计数与时钟状态
openocd -f openocd/st_nucleo_h7.cfg -c init \
  -c "echo [format 'press=%d clock_status=%d' [mrw 0x24000030] [mrw 0x24000034]]" -c exit
```

段大小演进：64 MHz 点灯 `text 4092 B` → 400 MHz 时钟 `7604 B` → 按键中断 `7820 B`
→ 修正 VOS 前置条件（`ConfigSupply` + `ACTVOSRDY`）后 **`text 8136 B` / `bss 1584 B`**。

## 已知限制

- 没有 SVD 文件（本机未安装），`launch.json` 里未配 `svdFile`，cortex-debug 的外设寄存器视图
  不可用（设断点、看变量、看反汇编都正常）。需要时把 `STM32H753x.svd` 放到 `svd/` 并在
  `launch.json` 增加 `"svdFile": "${workspaceFolder}/svd/STM32H753x.svd"`。
- 未加 `syscalls.c`，`printf` 不可用（链接用 `--specs=nosys.specs`）。
  后面要做串口打印时再补 `_write()` 重定向。
