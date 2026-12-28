# Tx-Acq-AutoLog：USER 键触发的一小时无人值守记录

本工程从 `Tx-Acq-FileLog` 复制，保留采集链、FileX/LevelX、SPI microSD、RTC、IWDG、
USB CDC/MSC 和全部控制台命令，增加“按键启动的一小时自动记录”：

- **上电空闲**：不采集，LD1 慢闪（1 Hz）。
- **短按 USER（B1，PC13/PA0）**：开始 3600 s 连续采集到 SD 卡，LD1 快闪（5 Hz）。
- **运行中再按一次**：提前停止；到 1 小时自动停止；停止后 LD1 常亮（DONE）。
- **停止后再次按键**：开始下一轮 1 小时记录。
- **文件编号不覆盖**：每次启动前扫描 SD 卡上已有的 `LOGnnnn.CSV`，从最大编号 +1 继续；
  仍按 64 KB 自动轮转。即使断电重启后重新按键，也不会覆盖之前的文件。
- **无需主机**：接 USB 电源即可运行（CN1 或 CN13 均可供电）；USART3 `/dev/ttyACM0`
  控制台和 USB CDC 保留用于调试，不影响自动流程。
- **控制台调试命令**：`autolog`（状态/剩余秒数/按键电平/下一个文件名）、
  `autolog start`、`autolog stop`、`autolog press`（经 monitor 线程模拟一次真实按键）。
- **时长配置**：`Core/Inc/app_config.h` 的 `APP_AUTOLOG_DURATION_MS`（默认
  `60UL * 60UL * 1000UL` = 1 小时）。
- **异常复位自动续采**：会话的起始/截止时间存到 RTC 备份寄存器（BKP1R~BKP3R，
  VBAT 域保持），运行中被看门狗/复位打断后，下次启动会自动继续剩余时间并写入下一个
  `LOGnnnn.CSV`；正常停止（按键/到点/控制台 stop）会清除标记，不会误续采。
- **复位原因落盘**：每次启动向 SD 卡根目录追加一行 `BOOT.LOG`，包含 `rsr=` 复位标志、
  `iwdg/pin/por/sft` 和上次看门狗 stall / 栈金丝雀信息（`prev_stall=` / `prev_stack=`）。
- **时间戳**：`epoch` 为真正的 Unix UTC 秒（RTC 本地时间按 `APP_RTC_UTC_OFFSET_S`
  换算，默认 EST = UTC-5，见 `Core/Inc/app_rtc.h`）；`ms` 取自 RTC 亚秒寄存器，
  `epoch + ms/1000` 连续无跳变。表头 `start=` 仍为本地时间。
- **写入节流**：CSV 记录每 20 条（约 1 s）flush 一次，轮转/停止时强制 flush，
  降低 SPI SD 卡的写放大和卡忙阻塞风险。

烧录与串口用法同前：`make -j8`、`make flash`，随后 `tools/board.sh run`（或按 RESET）；
详见仓库根目录 [tools/README.md](../tools/README.md)。

---

# NUCLEO-H753ZI 数据记录仪（阶段 3：采集 → CSV 落盘）

USB 数据记录仪移植的**第 3 步**：把阶段 1 的 ADC 采集链搬进 ThreadX 线程，
接上 **FileX + LevelX** 的 RAM 盘，把每个统计窗口写成一行 CSV，并能读回来校验。

## 线程结构

| 线程 | 优先级 | 职责 |
|---|---|---|
| `sampler` | 5 | 抽干 DMA 环形缓冲，按 500 帧聚合出窗口记录 |
| `writer` | 6 | 把记录格式化成 CSV 行，追加到当前 FileX 文件，超过 64 KB 轮转 |
| `console` | 8 | USART3 上行命令解释器 |
| `monitor` | 20 | 心跳（LD1 闪烁）|

采集链与阶段 1 相同：`TIM3 TRGO → ADC1(4 rank) → DMA1_Stream1 循环 → D2 SRAM 双半缓冲
→ 8 K 样本环形缓冲`，10 kHz 帧率、16 bit、36 MHz ADC 内核时钟（PLL2P）。

## 磁盘

`app_fxdisk.c/h` 从 H563ZI 工程**原样搬过来**：LevelX NOR 模拟器 + FileX，
8 块 × 16 扇区 × 512 B，全部在 RAM 里。它只依赖 `app_log_printf` 和 HAL 头，
所以换到 H7 不需要改一行。

> **注意：RAM 盘掉电/复位即清空。** 每次烧写后需要重新 `acq start` 生成文件。
> 真实 SD 卡是阶段 4 的事。

## 实测（2026-12-10，本板）

```
> acq start
acq start rc=0
> acq stop
acq stopped
ACQ run=0 ch=4 rate=10000Hz windows=56 samples=112640
ACQ trig=28188 drops=0 files=1 media_err=0
ACQ free_fail=0 full_fail=0 wloops=516 wrecv=56 wopenfail=0 wwritefail=0
ACQ file=LOG0000.CSV open=0
> ls
FS f=LOG0000.CSV size=4090
```

| 观测 | 读数 | 判读 |
|---|---|---|
| `trig` | 28,188 | TIM3 触发 ≈ 10 kHz |
| `windows` | 56 | 56 × 500 帧 = 28,000 帧 ≈ 2.8 s ✓ |
| `drops` | **0** | 环形缓冲无溢出 |
| `wrecv` | 56 | 写线程消费了全部记录 |
| `wopenfail` / `wwritefail` | **0 / 0** | FileX 打开与写入零失败 |
| 文件大小 | 4,090 B | 表头 + 56 行 |

CSV 内容（`cat LOG0000.CSV`，流式输出，5,530 B 那种长文件也能完整打印）：

```
#ACQ2 start=uptime epoch=0 ts=uptime_ms rate=10000 ch=4 frame=500
0,0,500,4,2715,10948,3175,2730,5234,3505,3226,4391,3796,2314,4362,2768
0,1,500,4,2762,3504,3093,2767,4085,3447,3378,4333,3767,2266,2046,2590
...
```

行格式与上游 `Tx-Usb-Data-Logger` 完全一致：`epoch,idx,count,nch,min0,max0,avg0[,...]`。
`epoch=0 / ts=uptime_ms` 是临时方案，阶段 5 接上 RTC 后换成真实时间戳。

模拟通路已知信号自检（不需要接线，PA4 同时是 DAC1_OUT1 和 ADC12_INP18）：

```
> dac 0      → PA4/INP18 raw=347
> dac 2048   → PA4/INP18 raw=32591
> dac 4095   → PA4/INP18 raw=65001
```

线性满量程，与阶段 0 的纯轮询探针一致。

## 命令

```
help                命令表
fs                  磁盘状态（挂载/容量/LevelX 统计）
ls                  文件列表
cat <name>          流式打印文件内容
acq start|stop      启停采集
acq                 统计
dac <0..4095>       驱动 PA4
adc                 用 ADC2/INP18 读回 PA4
```

## 踩到的三个坑

### 1. ThreadX 对象不能在内核启动前创建

`app_log_init()` 原来在 `main()` 里调用 `tx_mutex_create()`，`app_acq_system_init()`
里调用 `tx_queue_create()` —— 那时 `tx_kernel_enter()` 还没执行，内核的链表和计数
都是未初始化状态。现象：对象看似创建成功，之后的行为毫无逻辑。

修法：拆成两层。外设配置留在 `main()`（`app_*_system_init`），所有 ThreadX 对象
放到 `tx_application_define()` 里的 `app_*_thread_init()`。

### 2. `tx_queue_create()` 的 `message_size` 是 **ULONG 字数**，不是字节

```c
capacity = queue_size / (message_size * sizeof(ULONG));   /* ThreadX 源码 */
```

我按"字节"传了 `sizeof(void*)` = 4，于是 128 字节的内存只能放 8 条消息，播种第 9 条
时 `tx_queue_send` 返回失败 → 走进 `Error_Handler()`，而**我最初没检查返回值**，
表现为"窗口数永远是 0、丢弃数刚好等于窗口数"。

### 3. 队列交接最终被弃用（记录环更简单）

修完上面两点后，队列仍然自相矛盾：`tx_queue_info_get()` 报告 `avail=32`，
同一条队列的 `tx_queue_send(TX_NO_WAIT)` 却返回 `TX_QUEUE_FULL`（3），而写线程
确实挂在 `susp=1` 等着。三次尝试都没能让它自洽。

于是改成**单生产者/单消费者记录环**（32 槽，2 的幂，`head`/`tail` 索引遮蔽），
写线程每 tick 轮询一次：

```c
if (rec_tail == rec_head) { tx_thread_sleep(1); continue; }
```

对 RAM 盘这种快介质完全够用，而且把 back-pressure 变成可见的 `full_fail` 计数，
不再有不可解释的状态。等阶段 4 换成慢速 SD 卡、需要真正的阻塞交接时再引入信号量。

## 与上游 H563ZI 工程的差异

| 方面 | H563ZI | 本工程 |
|---|---|---|
| DMA | GPDMA1 链表 + TrustZone 属性 | DMA1_Stream1 循环 |
| ADC | 12 bit / 250 MHz 上限 / 24.5 cycles | 16 bit / 36 MHz / 64.5 cycles |
| 内部通道 | ADC1 直接可读 VREFINT | 仅 ADC3 可读（本阶段未用）|
| 记录交接 | `TX_QUEUE` | 记录环（见坑 3）|
| 落盘介质 | LevelX RAM 盘 / SPI SD | 目前仅 RAM 盘 |
| 命令集 | 完整（acq/fs/rtc/dma/fault…） | 最小集（见上表）|

## 阶段 4：SPI microSD（驱动已就位，等待接线）

`app_sdspi.c/h` 已从 H563ZI 工程移植过来，改动只有三处：

| 项 | H563ZI | 本工程 |
|---|---|---|
| MISO | PG9 | **PA6**（Nucleo-144 的 D12）|
| 初始化时钟 | CLKP 64 MHz / 256 = 250 kHz | **PLL2P 36 MHz / 256 = 140 kHz**（PLL2 本来就为 ADC 开着）|
| 数据时钟 | PLL1Q 250 MHz / 128 = 1.95 MHz | PLL1Q 200 MHz / 128 = **1.56 MHz** |
| 时钟选择宏 | `RCC_PERIPHCLK_SPI1` / `Spi1ClockSelection` | `RCC_PERIPHCLK_SPI123` / `Spi123ClockSelection` |

### 接线（NUCLEO-H753ZI 没有卡座，需要转接模块）

| 模块 | MCU | Arduino |
|---|---|---|
| SCK / CLK | PA5 | D13 |
| MISO / DO | PA6 | D12 |
| MOSI / DI | PB5 | D11 |
| CS / SS | PD14 | D10 |
| VCC | 3V3 | — |
| GND | GND | — |

microSD 是 3.3 V 器件，**不要接 5 V**。卡建议 FAT32、≤32 GB。

### 命令与判据

```
> sd                  初始化并打印卡信息 / 引脚电平 / MISO 静态电平
> sdread 0            读 512 B 引导扇区，应看到 55 AA
> sdwrite 1000        写入递增图案并回读比较，应打印 MATCH
```

未接线时的基线（已实测，可用于对比）：

```
> sd
sd init rc=-1 step=1 ready=0 blocks=0 addrd=0
SD ready=0 spi_state=1 status=0 err=0 probe=ff csd=ee
SD PIN cs=1 sck=0 mosi=1 miso=1
SD MISO pa6 none=1 up=1 down=0 floating(no-wire?)
```

识别成功时应看到 `ready=1`、`blocks=` 非零，`sdread 0` 的第 510/511 字节为 `55 aa`。
`app_sdspi_init_step()` 的失败阶段码（1 CMD0、2 CMD8 echo、4 CMD55、5 ACMD41…）
可以直接定位卡在协议哪一步。

> **卡里如果有数据，`sdwrite` 会覆盖指定 LBA。** 先用一张空卡或确认过的卡，
> 从 `sdread 0` 开始。

## 阶段 4b：FileX 挂到真实 SD 卡（已完成）

`app_fxsd.c/h` 从上游工程原样搬入（它是零 HAL 依赖的，只调用 `app_sdspi`）。采集写入
端做成可切换介质：

| 介质 | 命令 | 说明 |
|---|---|---|
| RAM 盘（LevelX NOR 模拟器） | `medium 0` | 掉电即失，用于无卡时回归 |
| SPI microSD（FileX） | `medium 1` | 挂在卡上**现有 FAT32 分区**，不格式化 |

上电时自动尝试挂载 SD，失败则回落到 RAM 盘并打印 `logging to RAM disk`。

### 实测（2026-12-10，本板 + 29 GB microSD）

```
> medium 1
SD fs mounted=1 part_lba=2048 total_sectors=61267967 format_sectors=0
SD fs free_mb=29904 status=0 bytes_per_sector=512 spc=64
SD fs drv reads=2 writes=0 sectors_written=0

> acq start ... acq stop
ACQ windows=56 samples=112640 drops=0
ACQ files=1 media_err=0 wopenfail=0 wwritefail=0
ACQ file=LOG0000.CSV

> cat LOG0000.CSV
#ACQ2 start=uptime epoch=0 ts=uptime_ms rate=10000 ch=4 frame=500
0,0,500,4,2322,3370,2844,2395,3984,3202,2968,4032,3485,1690,3766,2518
...
-- 4090 bytes in LOG0000.CSV (rc=0)
```

**不破坏已有数据**：驱动用 `sd_part_lba`（本卡为 2048）把 FileX 的逻辑扇区偏到现有分区，
只新增 `LOGnnnn.CSV`，卡上原有的 `wave*.csv` / `shot*.bmp` 不受影响。

### 这一步踩到的三个坑

**1. R1 响应提前一个字节（NCR）**

```
SD PROBE rx=3f 01 ff ff ...
```

`0x01` 是 CMD0 的正确应答（idle），而 `0x3f` 是卡"在字节边界前开始驱动"产生的过渡字节。
旧 `sd_read_response()` 见到 bit7=0 就当 R1，于是把 `0x3F`（带一堆错误位）当响应，判为失败。
SD 规范里 NCR 是 **1–8 字节**，命令后第一个字节本就不该是响应：
现在先丢弃一个字节再轮询。

**2. 选 PLL2 当 SPI 时钟打断 ADC（最隐蔽的一个）**

`sd_reconfigure()` 里为了拿 140 kHz 初始化时钟，选了 `RCC_SPI123CLKSOURCE_PLL2`。但
`HAL_RCCEx_PeriphCLKConfig()` 会用传进去的 `RCC_PeriphCLKInitTypeDef` **重配 PLL**，而
这个结构体里只有 SPI 字段被填过，`PLL2` 部分是**全零** → PLL2 被写成 M=N=P=0，ADC 的
36 MHz 内核时钟直接没了。

现象：跑一次 `sd` 之后，采集从 50 kSPS 掉到 1.4 kSPS，而 `acq_status` 仍是 0、没有任何报错。
现在两个相位都用 **PLL1Q**（781 kHz 初始化 / 1.56 MHz 数据），完全不碰 PLL2。

**3. `app_fxsd_system_init()` 漏调**

只调了 `app_fxdisk_system_init()`，SD 介质的 `TX_MUTEX` 没创建 →
`acq_medium->lock()` 失败 → 每条记录都打不开文件（`wopenfail=56`）。
顺带修掉"打开失败也递增文件名"，否则一次挂载问题就烧掉 `LOG0000..LOG0055`。

### 硬件注意事项（血泪）

* **供电极性**：本模块带 5V→3.3V 稳压器，VCC 必须接 **+5V**。反接会把板子 3V3 拉到
  1.15 V（ST-LINK 限流保护救回了板子，见下面"复位后电压"一栏）。接线前先只看丝印确认
  `GND`/`VCC` 顺序。
* **PA5 / PA6 / PB5 / PD14 是 3.3 V 电平（DS12117 标 `TT_h` / `TT_a`），不是 5 V 容忍**。
  模块若把 MISO 抬到 5 V，不能直接进 PA6。
* 复位后 `Target voltage` 必须回到 **3.28 V** 左右，否则先断开外设再上电。

# 阶段 5：RTC 时间戳 + 独立看门狗 + 自检

日志里不能只有"上电后第几毫秒"，必须有真实时间；同时要能证明"数据还在正常写"，
而不是悄悄停了。阶段 5 补上这两件事。

## 新增内容

| 模块 | 作用 |
| --- | --- |
| `app_rtc.c/h` | LSE 32.768 kHz 晶体走时（失败退 LSI），用 `RTC->BKP0R` 的 magic 区分冷启动/热复位 |
| `app_watchdog.c/h` | IWDG1（4 s 超时、500 ms 喂狗）+ 心跳监督 + LD3 红灯 |
| `app_stacks.c/h` | 4 个线程栈的填充字节（0xEF）高水位检测，栈被写穿也算故障 |
| `soak` 命令 | 定时跑真实采集，断言窗口号单调、drops 与 media_err 不变 |

`app_config.h` 集中了心跳 id、`APP_HB_STALL_MS 1500`、`APP_WDG_TIMEOUT_MS 4000`、
`APP_WDG_FEED_MS 500`、`APP_MONITOR_PERIOD_MS 100`。

设计要点：monitor 线程（优先级 20，最闲的一个）每 100 ms 检查其余三个线程的心跳；
任何一个超过 1.5 s 没打心跳，就**停止喂狗**，4 s 后 IWDG 复位整机。
喂狗的线程自己不被监督（"喂狗的不能被自己监督"），所以第 0 项在轮询里被跳过。

### CSV 现在长这样

```
#ACQ2 start=2026-01-25 10:32:27 epoch=822652347 ts=epoch_s,ms rate=10000 ch=4 frame=500
822652347,749,0,500,4,2258,11418,2924, ...,2550
822652347,799,1,500,4,2383,3405,2922, ...,2588
...
822652351,659,78,500,4,2365,3429,2839, ...,2506
```

`epoch` 从 2000-01-01 起算（不是 Unix epoch），每行再加毫秒，20 窗/秒下不会出现
"一整秒的记录时间戳全一样"。时间戳在**窗口关闭时**打（sampler 线程），不是在写盘时打，
否则环形缓冲的滞留会让时间漂几十毫秒。

## 实测（NUCLEO-H753ZI + 板载 32.768 kHz 晶体）

```
RTC ready=1 source=lse(32.768kHz) time=2026-01-25 10:32:14 epoch=822652334
iwdg armed (timeout=4000ms)
soak PASS windows=99 samples=199680 drops=0 media_err=0 files=1 19.8 win/s
STACK monitor=720/1024 console=1328/4096 sampler=436/2048 writer=1800/4096
```

故意制造故障（`wdg stall sampler 1`，即让 sampler 停止心跳）：

```
hb sampler stall=1 (IWDG resets in ~5500ms)
WATCHDOG stall=sampler no-heartbeat=1500ms; stop feeding IWDG
<整机复位>
H753ZI data logger (stage 5: rtc+wdg)
RTC ready=1 source=lse(32.768kHz) time=2026-01-25 10:32:51 epoch=822652371
```

注意复位后时间**接着走**（10:32:51）——备份域不随 NRST 复位，这也是为什么
`BKP0R` 里有 magic 时驱动不去重设日历。

## 踩到的坑

**1. 热复位后 RTC 读出来是 2029 年（最贵的一个）**

冷启动正常，`rtc set 2026-01-25 10:30:00` 之后读回也正常；但**一复位**就变成
`time=2029-09-08 01:56:06 epoch=936842166`，而且两次读数一模一样（"不走"）。

寄存器其实完全正常（OpenOCD 读 `RTC->TR=0x00103056` = 10:30:56，`DR` 是 2026 年），
所以问题在读侧。原因在上游代码的热复位分支：

```c
if (warm != 0U) { rtc_source = RTC_SRC_LSE; rtc_ready = 1U; return 0; }   /* 提前返回 */
```

提前返回意味着**从没给 `hrtc.Instance` 赋值**（`hrtc` 是 static，全零）。而
`HAL_RTC_GetTime()` 只做 `hrtc->Instance->TR`，**不检查 State**，于是从地址 0x10
（H7 的 ITCM，读出来是稳定垃圾）读了一份"看起来很像日期"的数据，还返回 `HAL_OK`。

修法：热复位也走 `HAL_RTC_Init()`。H7 的 `HAL_RTC_Init()` 开头会检查
`__HAL_RTC_IS_CALENDAR_INITIALIZED()`（ISR 的 INITS 位），日历已初始化时它
**完全不碰 PRER / TR / DR**，只把句柄置为 `READY`。时钟源则用
`__HAL_RCC_GET_RTC_SOURCE()` 从 BDCR 读回来，而不是猜。

**2. H5 与 H7 不是同一个 RTC IP**

从 H563ZI 搬过来的 `app_rtc.c` 编译不过，三处差异：

* `TAMP->BKP0R` → H7 的备份寄存器在 RTC 里：`RTC->BKP0R`；
* H7 的 `RTC_InitTypeDef` 没有 `OutPutRemap`（H5 有）；
* H7 没有 `BinMode` / `RTC_BINARY_NONE`（H5 的 RTC 支持二进制模式）。

**3. `%.1f` 在 newlib-nano 下什么都不打印**

`soak` 第一版用 `printf("%.1f win/s", ...)`，结果那一段是空的。链接的是
`--specs=nano.specs` 且没有 `-u _printf_float`，浮点格式化整个被裁掉（不报错）。
改成整数运算打 `%lu.%lu`：`rate_x10 = win * 10000 / elapsed_ms`。

**4. `soak` 自己把看门狗招来了**

`soak` 在 console 线程里跑 5 s，期间 console 线程没打心跳 → monitor 判它 stalled →
停止喂狗 → 复位。这是**误报**：线程活着，只是忙着执行长命令。修法是在 soak 循环里
继续 `app_hb_mark(APP_HB_CONSOLE)`（长命令算活着，只有真卡死才算死）。
顺带补了一条正确性修复：stall 恢复后要清掉 LD3 红灯并把 `stall_reported` 复位，
否则红灯一直亮着，无法区分"曾经抖了一下"和"现在仍然坏"。

**5. IWDG 不能在 `main()` 里就开**

4 s 窗口从开狗那刻开始计。`main()` 之后还要 `tx_kernel_enter()`、挂载 FileX、
创建线程，慢一点（尤其是 SD 卡）就会自己复位。改成 monitor 线程第一次循环时才
`app_watchdog_init()`，此时系统已经跑起来了。

**6. `app_stacks_bind()` 必须在 `tx_thread_create()` 之前**

`app_stacks_bind()` 会 `memset(base, 0xEF, size)` 打填充。如果放在 `tx_thread_create()`
之后，会把 ThreadX 写在栈顶的**初始上下文帧**（R0-R3/R12/LR/PC/xPSR）一起擦掉。
放入顺序：先 bind 全部 4 个栈，再 create 4 个线程。

**7. 心跳/栈的名字表要跟着枚举裁**

`app_watchdog.c` 和 `app_stacks.c` 里的名字表是上游 9 项（含 logger/prod_a/usb_*），
本工程枚举只有 4 项，直接编译是 `excess elements in array initializer` 警告 +
数组越界读。裁到 4 项。

## 命令一览（阶段 5 新增）

| 命令 | 说明 |
| --- | --- |
| `rtc` | 时钟状态：源、当前时间、epoch |
| `rtc set 2026-01-25 10:30:00` | 设置日历 |
| `wdg` | IWDG 参数 + 各线程心跳计数 |
| `wdg stall <hb> [0\|1]` | 人为冻结某个心跳，用来验证真的会复位 |
| `stacks` | 4 个线程的栈最高水位 / 总大小 |
| `soak [秒]` | 跑 N 秒采集并断言关键不变量（默认 10 s） |

# 阶段 6：USBX CDC-ACM 虚拟串口（OTG_FS / CN13）

让板子通过 CN13（micro-AB，PA11/PA12）枚举成一个虚拟串口，控制台和日志同时出现在
USART3 和 USB 上。插上 USB 后 Linux 得到 `/dev/ttyACM1`，可当普通串口用。

## 做了什么

| 文件 | 作用 |
| --- | --- |
| `Core/Src/app_usb.c/h` | CDC-ACM 设备框架、字符串描述符、USBX 初始化、收发线程、诊断 |
| `Core/Inc/ux_user.h` | USBX 用户配置（只启用设备侧、1 个 class） |
| `Core/Inc/ux_stm32_config.h` | 让 USBX 的 HAL PCD 端口看到 `PCD_HandleTypeDef`，`UX_DCD_STM32_MAX_ED=4` |
| `Core/Src/stm32h7xx_it.c` | `OTG_FS_IRQHandler` → `HAL_PCD_IRQHandler`（顺带记录粘性中断标志） |
| `Core/Src/app_log.c` | 每条日志同时写 UART 和 CDC（异步，主机不在也不阻塞 UART） |
| `Core/Src/main.c` | `usb_rx`(9) / `usb_tx`(10) 两个线程；控制台同时收 USART3 和 USB 的输入 |

USBX 的 **STM32 设备控制器端口**（`usbx/common/usbx_stm32_device_controllers/`）是纯
HAL PCD 接口，没有直接操作 OTG 寄存器，所以从 H5 包拿到 H7 上可用；需要改的只是：
`Instance = USB_OTG_FS`、`PCD_SPEED_FULL`、`dev_endpoints = 4`、PA11/PA12 用
`GPIO_AF10_OTG1_FS`。

### 48 MHz 时钟：用 HSI48 + CRS，不要用 PLL3Q

`HAL_RCCEx_PeriphCLKConfig()` 会重配结构体里点到的任何 PLL。阶段 4b 已经因为
"选了 PLL2 当 SPI 时钟，`PLL2` 字段全零"把 ADC 的 36 MHz 打掉一次；选
`RCC_USBCLKSOURCE_PLL3` 会重演同样的戏，而且还得把 PLL2 完整填对才不伤 ADC。
所以这里直接用 **HSI48**（工厂校准，CRS 用 USB SOF 自动微调），一个 PLL 都不碰：

```c
RCC->CR |= RCC_CR_HSI48ON;
while ((RCC->CR & RCC_CR_HSI48RDY) == 0U) {}
clk.PeriphClockSelection = RCC_PERIPHCLK_USB;
clk.UsbClockSelection    = RCC_USBCLKSOURCE_HSI48;
HAL_RCCEx_PeriphCLKConfig(&clk);
__HAL_RCC_CRS_CLK_ENABLE();
LL_CRS_SetSyncSignalSource(LL_CRS_SYNC_SOURCE_USB);
LL_CRS_EnableFreqErrorCounter();
LL_CRS_EnableAutoTrimming();
```

`D2CCIP2R.USBSEL = 0b11` 就是 HSI48（RM0433 8.7.21），读回来是 3 是正常的。

## 实测

```
# 主机侧
Bus 001 Device 031: ID 0483:5740 STMicroelectronics Virtual COM Port
crw-rw-rw- 1 root dialout 166, 1  /dev/ttyACM1

# 板子侧（全部命令都是通过 USB 口打进去的）
USB ready=1 connected=1 rx=14 tx=498 rx_drop=0 tx_drop=189 act=1 deact=0
soak PASS windows=99 samples=199680 drops=0 media_err=0 files=1 19.8 win/s
STACK monitor=720/1024 console=1636/4096 sampler=436/2048 writer=1800/4096 usb_rx=792/2048 usb_tx=996/1536
iwdg timeout=4000ms feed=500ms feeds=56
  hb monitor 282  hb console 2361  hb sampler 2825  hb writer 2907  hb usb_rx 277  hb usb_tx 291
```

看门狗复位后**不需要重新插线**：主机自动重新枚举（Device 031），`/dev/ttyACM1` 回来，
命令继续可用。

## 踩到的坑（按花费时间排序）

**1. `HAL_PWREx_EnableUSBReg()` 在 NUCLEO-144 上是错的，而且这个错误会"粘住"**

现象：USBX 初始化成功、`irq` 只有 1 次、`DCTL=0`（上拉已使能）、PHY 已上电，
但 **DP/DM 始终是低电平**，主机看不到任何设备。

UM2407 里 `SB13 ON` 表示 VDD33_USB 由板上的 3V3 供电（外部供电），这时内部 USB
稳压器必须**旁路**。而 `PWR_CR3.USBREGEN` **不会被系统复位清零**：先前的固件把它置 1
之后，每 次复位都保持着，于是 VDD33USB 没有电、`PWR_CR3.USB33RDY=0`，收发器的
1.5 kΩ 上拉自然不出现——而所有状态寄存器看起来都正常。

```c
PWR->CR3 &= ~PWR_CR3_USBREGEN;      /* 外部 3V3 供电 -> 必须旁路 */
HAL_PWREx_EnableUSBVoltageDetector();  /* USB33DEN=1，之后 USB33RDY 才有意义 */
```

判据：`PWR->CR3` 的 bit24(USB33DEN)=1、bit25(USBREGEN)=0、bit26(USB33RDY)=1。
`USB33RDY=0` 就是"这个域没电"，别再往下查了。

**2. USBX 6.x 的字符串框架不是"原始描述符"**

上游 H563ZI 的代码把字符串框架写成 `{长度, 0x03, ASCII...}`（旧格式）。
USBX 6.x 要的是（见 `usbx/samples/demo_usbx.c`）：

```
byte 0..1  语言 ID（小端，0x09 0x04）
byte 2     字符串索引
byte 3     字符个数（描述符头和 UTF-16 由 USBX 自己加）
byte 4..   ASCII，无结尾 0
```

语言 ID 框架则**只放 ID**：`{0x09, 0x04}`，长度 2。

用旧格式的后果：主机拿到的 langid 是 `0x0304`，随后请求字符串索引 4；USBX 顺着框架
往后走，走过数组末尾，在 SETUP 中断里读 `0x24080009`（AXI SRAM 之外）→ **BusFault →
HardFault**。表现是板子每 4~5 秒复位一次、没有任何打印（见坑 4）。

顺便：缓冲要留够，并且加边界检查。上游 `APP_USB_STRING_MAX=96` 刚好只够它自己的
厂商名；本工程改成 `"stm32_project"`（13 字符）后需要 104 字节，溢出 8 字节。

**3. 必须有 IAD 描述符，否则 class 永远不会 ACTIVATE**

`SET_CONFIGURATION` 时 USBX 在 `_ux_device_stack_configuration_set()` 里把 class 绑到
接口：`interface_class_array[bInterfaceNumber] = class_inst`。用 GDB 断点看到
`_ux_device_stack_interface_start()` 里 **`class_ptr == NULL`**，所以
`ux_device_class_cdc_acm_activate()` 从不被调用：`usb_cdc` 一直是 `UX_NULL`，
主机的 `SET_LINE_CODING` 被 STALL，`usb_connected` 永远 0。

补上 8 字节 IAD（`0x08,0x0B, bFirstInterface=0, bInterfaceCount=2, 0x02,0x02,0x01, 0`），
`wTotalLength` 67 → 75，立刻 `act=1 connected=1`。这也是 Windows 加载 `usbser.sys`
的条件。

**4. 一个高优先级线程空转会把看门狗"饿死"，而且不留任何日志**

`ux_device_class_cdc_acm_read()` 在没数据/出错时会**立即返回**。原来的循环于是以
优先级 9 空转，monitor（优先级 20，唯一的喂狗者）再也拿不到 CPU，于是：没有
`WATCHDOG stall=...` 打印、没有堆栈报告、4 秒后 IWDG 复位，如此循环。

修法：读不到东西就 `tx_thread_sleep(1)`。

诊断手段（值得记住）：用 GDB 连 OpenOCD，直接看 ThreadX 变量——
`p spy_thread.tx_thread_state` 全为 4（sleep）、CPU 停在 `HardFault_Handler`，
一眼就能分辨"线程都睡了"还是"有线程在跑"。

**5. `-DUX_INCLUDE_USER_DEFINE_FILE` 不加，`ux_user.h` 会被静默忽略**

症状：`UX_MAX_SLAVE_CLASS_DRIVER` 读出来是默认值 2 而不是我们写的 1。
更麻烦的是：**改 `DEFS` 不会让 make 重编已有的 .o**，于是 USBX 库（2）和应用（1）
对 `_ux_system_slave` 的结构体布局不一致，读出来全是垃圾。
改 Makefile 的 `DEFS` 之后必须 `make clean`。

**6. FIFO 大小要自己配**

H7 的 `USB_DevInit()` 只把 `DIEPTXF[]` 清零，**不编程 FIFO 大小**；复位值里 EP0 的
TX FIFO 只有 4 个字（16 字节），比一个 64 字节控制包还小。现在显式分配
（OTG_FS 总共 320 字）：RX 128 / TX0 64 / TX1 32 / TX3 64 = 288 字。

**7. Linux 枚举失败后不会自己重试**

一旦某个端口枚举失败，Linux 会放弃它，只有物理拔插才会重新枚举。为此加了
`usbrecon` 命令：软件拉低 D+ 上拉 200 ms 再放回，等于"软拔插"。调试期间它省掉了
无数次起身插线。

**8. `soak` 跑第二次会报 FAIL（阶段 5 的 bug，阶段 6 才发现）**

`app_acq_start()` 会按设计把统计计数器清零，而 `run_soak()` 在 start *之前*就采样了基线，
于是第二次执行时 `now - before` 下溢：

```
soak FAIL windows=4294967200 ... 4294007.2 win/s
```

改成 start 之后再取基线即可。教训：自检工具本身也要被反复执行验证——只跑一次永远发现不了。

## 命令一览（阶段 6 新增）

| 命令 | 说明 |
| --- | --- |
| `usb` | CDC 状态：ready/connected/rx/tx/丢弃计数、activate 次数 |
| `usbregs` | USBX/PCD 状态、粘性中断标志、GINTSTS/GOTGCTL/DSTS/DCTL、最后一次 SETUP 包、EP0 stall、FIFO 与时钟 |
| `usbtest` | 软件开关 D+ 上拉并打印 PAD 电平（区分"收发器没上拉"和"线没接/主机没反应"） |
| `usbrecon` | 拉低上拉 200 ms，让主机重新枚举 |
| `level` | 用 ADC2 轮询读 A0/A1/A2/A3/PA4 的 16 位码值（8 次平均），打印码值与 mV |

`level` 是 2026-12-11 为"ADC 到底好不好"这个问题加的：它走 ADC2，不碰 ADC1 的 DMA
扫表，所以采集运行时也能读；配合 `dac <code>` 就构成"给一个已知电压、在另一个通道上
量回来"的测试。用它把 PA4 用一根线接到 A1 后，五点误差 ≤0.1 %（两端是摆幅限制），
详细数据在 `NUCLEO-H753ZI_ADC-Probe/README.md` 的"决定性复验"一节。

注意 `level` 不能一次 `Start` 后连读多次：ADC2 是单次模式，转换完自己就停了，
第二次 `PollForConversion` 必然超时（第一版就是这么错的，返回 rc=-3）。

# 阶段 7：USBX MSC——把 SD 卡导出成只读 U 盘

插上 CN13 后，PC 上除了 `/dev/ttyACM1`（CDC 控制台），还多出一个 **29.2 GB 只读 U 盘**，
可以直接把卡上的 `LOGxxxx.CSV` 拷走。

```
$ lsblk
sdg          29.2G  1                      # RO=1，vendor/model 来自 SCSI INQUIRY
└─sdg1       29.2G  1 vfat /media/aijun/1234-5678
$ head -2 /media/aijun/1234-5678/LOG0000.CSV
#ACQ2 start=2026-01-25 11:29:51 epoch=822655791 ts=epoch_s,ms rate=10000 ch=4 frame=500
822655791,839,0,500,4,2394,10752,2922,...
```

**只读是设计选择**：采集期间 FileX 一直在写同一张卡，如果主机也能写，两边的 FAT 缓存就会
互相踩。块级访问由 `app_sdspi.c` 里的互斥量串行化（FileX 和 MSC 都走
`app_sdspi_read_block()`），所以主机读、板子写可以同时进行，实测采集零丢点。

## 新增内容

| 文件 | 作用 |
| --- | --- |
| `Core/Src/app_msc.c/h` | LUN 参数与 5 个介质回调（read/write/flush/status/notification），全部转发到 `app_sdspi` |
| `Core/Src/app_sdspi.c` | 新增块级互斥量（`app_sdspi_lock_init()`），读/写原语改为内部实现 + 加锁包装 |
| `Core/Src/app_usb.c` | 设备框架扩成 3 个接口（CDC 2 + MSC 1）、两个 IAD、EP 分配、FIFO 重新划分 |
| `Core/Inc/ux_user.h` | `UX_MAX_SLAVE_CLASS_DRIVER=2`、`UX_MAX_SLAVE_INTERFACES=4`、`UX_MAX_SLAVE_LUN=1`、`UX_DEVICE_BIDIRECTIONAL_ENDPOINT_SUPPORT` |

接口与端点分配（OTG_FS 只有 **EP0..EP3** 四个端点，这是本阶段最硬的约束）：

| 端点 | 用途 |
| --- | --- |
| 0x81 (EP1 IN) | CDC 通知（serial state） |
| 0x02 (EP2 OUT) | CDC 数据 OUT |
| 0x83 (EP3 IN) | CDC 数据 IN |
| 0x82 (EP2 IN) | MSC bulk IN（与 CDC 共用端点号 2，方向不同） |
| 0x03 (EP3 OUT) | MSC bulk OUT（同上，共用端点号 3） |

FIFO（总计 320 字）：RX 96 / TX0 64 / TX1 16 / TX2 64 / TX3 32 = 272。

## 踩到的坑

**1. OTG_FS 只有 4 个端点，不能随手给 MSC 分配 EP4/EP5**

第一版把 MSC 放在 0x84/0x05，主机能枚举、`usb-storage` 也能绑定，但**永远没有块设备**：
`_stm32_ed_get()` 里 `ep_num >= hpcd->Init.dev_endpoints`（=4）直接返回 NULL。必须把
MSC 塞进 EP1..EP3 的空闲方向。

**2. 复用端点号需要 `UX_DEVICE_BIDIRECTIONAL_ENDPOINT_SUPPORT`**

不定义这个宏时，STM32 DCD 只用 `ux_dcd_stm32_ed[]` 一张表按端点号索引，CDC 的 EP2 OUT
占掉 2 号之后，MSC 的 EP2 IN 直接被拒（`UX_NO_ED_AVAILABLE`），现象是接口 2 的
`endpoints=0`、class 从未 ACTIVATE。定义后 IN/OUT 分成两张表。

**3. 单接口功能也必须有 IAD**

ST 自己的 MSC 例程没有 IAD，但在本工程的复合设备里，**没有 IAD 的接口 2 不会绑定
class**（`interface_class_array[2]` 为 NULL → 不 ACTIVATE → 主机的 SCSI 命令被 STALL）。
给 MSC 加一个 `bInterfaceCount=1` 的 IAD 后立刻 `act=1`。阶段 6 的 CDC 也是同一个原因。

**4. INQUIRY 的字符串是"指针"不是"缓冲"**

`ux_slave_class_storage_parameter_vendor_id` 等是 `UCHAR *`，`memcpy` 进去会写空指针。
直接赋值指针，并且字符串必须是 8/16/4/8 字节定长（SCSI 固定字段）。

**5. 容量在 class 注册时被拷走，之后插卡不会自动更新**

`ux_device_class_storage_initialize()` 把 `media_last_lba` 拷贝到 class 实例里。开机时
卡没插好 → 主机看到 0 扇区，之后插卡也没用。现在在 `media_status` / `activate` 回调里用
`app_sdspi_blocks()` 刷新 class 实例里的 `ux_slave_class_storage_media_last_lba`。

**6. 长突发读会把卡卡在数据相位里（硬件层面）**

主机读 288 KB 的位图时（约 720 个单块命令），卡有一次卡死：CMD0 只回 `0x00`、
MISO 被持续拉低，`app_sdspi_init()` 连续 5 次重试（含 2048 个恢复时钟）都救不回来，
**必须给 SD 模块断电 2 秒**。诊断命令：`sd`（看 `sd init rc/step`）、`sdprobe`（原始
CMD0 字节）、`sd miso`（MISO 是否被驱动）。在跳线连接的长线上跑到 1.56 MHz 属于临界，
如果复现频繁，把 `SD_CLK_DATA_SOURCE` 的预分频再降一档。

**7. `make` 不跟踪 `DEFS` 变化（阶段 6 已经吃过一次）**

`ux_user.h` 是头文件，`-MMD` 会跟踪它的依赖，改它没问题；但改 `Makefile` 里的 `-D…`
必须 `make clean`，否则 USBX 库和应用会按不同的结构体布局编译（`_ux_system_slave` 里
`ux_system_slave_max_class` 的有无就是这样一个开关）。

## 实测

```
MSC lun0 last_lba=61270015 card=61270016 ro=1 act=1 status=725 reads=721 blocks=2810 err=0
soak PASS windows=99 samples=199680 drops=0 media_err=0 files=1 19.8 win/s
# 主机侧同时挂着 /dev/sdg，边采集边读卡：0 丢点、0 介质错误
```

吞吐：约 **50 kB/s**（单块 CMD17，1.56 MHz SPI）。30 MB 的卡整盘拷贝要 10 分钟量级，
日常拷几个 CSV 完全够用；再快就得看阶段 8。

# 阶段 8：CMD18 多块读 + 提高 SPI 时钟

阶段 7 的读是"每个扇区一条 CMD17"，吞吐约 50 kB/s。这一阶段做了两件事，并且
**先量清楚瓶颈在哪**，不然容易优化错对象。

## 先定位瓶颈：不是命令开销，是 SPI 时钟

加了一个 `sdbench`，它先用 CMD17 和 CMD18 各读同一段 8 个块并**逐字节比对**，
再分别测 1/4/8 块一次命令的吞吐：

```
SD bench: 8 blocks via CMD17 vs CMD18 identical=YES
SD bench: 1 blk/CMD18,  32768 B in  42469 us ->  771 kB/s      （12.5 MHz）
SD bench: 4 blk/CMD18,  32768 B in  44210 us ->  741 kB/s
SD bench: 8 blk/CMD18,  32768 B in  47675 us ->  687 kB/s      （6.25 MHz）
```

结论很反直觉：在 1.56 MHz 下，单块读就已经跑到 **174 kB/s**，而这条链路的理论上限
是 1.56 MHz ÷ 8 = **195 kB/s**——也就是说 SPI 时钟已经被用掉 95%，多块命令最多只
省几个百分点的开销。所以真正的杠杆是**时钟**，CMD18 只是顺带。

时钟扫描（每次都是 16–32 MB 连续读，`sdsoak`）：

| 数据时钟 | 预分频 | 连续读吞吐 | 结论 |
| --- | --- | --- | --- |
| 1.56 MHz | /128 | ~174 kB/s | 阶段 7 的水平 |
| 3.13 MHz | /64 | **359 kB/s** | 线性翻倍 |
| 6.25 MHz | /32 | **671 kB/s** | 再翻倍，**选它做默认** |
| 12.5 MHz | /16 | **770 kB/s** | 只快 15 %，跳线上余量小 |

12.5 MHz 并没有跑到理论值（1.56 MB/s），说明这时瓶颈换成了卡本身和每块的固定开销；
再往上加时钟收益已经很小。默认取 **6.25 MHz**：拿到 12.5 MHz 的 87 %，而在 20 cm
杜邦线上留着 2 倍余量（这张卡在 1.56 MHz 时就卡死过一次，见阶段 7）。

```
SD soak: 16384 KB in 24969 ms -> 671 kB/s errors=0 card=alive    （6.25 MHz）
SD soak: 32768 KB in 43540 ms -> 770 kB/s errors=0 card=alive    （12.5 MHz）
```

改时钟只需改一个宏：`SD_SPI_PRESC_DATA`，注释里写了换算。

## 主机端：真正用户看到的数字

阶段 7 拿同一个 288 KB 位图量过：`cat` 一次要 **5.8 s**，约 50 kB/s。现在：

| 测量方式 | 数据量 | 用时 | 吞吐 |
| --- | --- | --- | --- |
| 同一个 288 KB 文件（首次读） | 288 KB | 0.67 s | **432 kB/s** |
| 20 个不同文件（避开页缓存） | 2.79 MB | 6.11 s | **479 kB/s** |
| `O_DIRECT` 完全绕过缓存 | 142 KB（23 个小文件） | 0.37 s | **399 kB/s** |
| 采集进行中，`O_DIRECT` 读卡 | 128 KB | 0.37 s | **356 kB/s**（`drops=0 media_err=0`） |

**约 9.6 倍**。板子侧的 `msc` 计数同时证明多块读真的生效了：

```
MSC lun0 last_lba=61270015 card=61270016 ro=1 act=1 status=2100 reads=2096 blocks=16468 err=0
```

2096 次 `media_read` 覆盖 16468 个块 = **平均 7.86 块/命令**，也就是每次都在用 8 块的
CMD18（最后不足 8 块的那次摊平了平均值）。

SD 层本身能跑 671 kB/s，主机只看到 479 kB/s——剩下的 30 % 是 USB 全速（12 Mbps，
理论 1.5 MB/s）加上 bulk-only 协议的 CBW/CSW 开销。所以再往上堆 SD 时钟，用户端
几乎不会再有改善；要更快只能上 USB 高速口（这块板的 OTG_HS 没接出来）。

## 改了什么

| 位置 | 改动 |
| --- | --- |
| `app_sdspi.c` | 新增 `sd_read_multi()`（CMD18 + 每条命令一次 CMD12）；`sd_read_one()` 保留 CMD17 给单块路径 |
| `app_sdspi.c` | MOSI 的 0xFF 缓冲改成静态、只在 init 填一次（原来每块用 512 次存储重新填） |
| `app_sdspi.h` | `app_sdspi_read_blocks()`、`app_sdspi_bench()`、`app_sdspi_soak()` |
| `ux_user.h` | `UX_SLAVE_REQUEST_DATA_MAX_LENGTH = 4096` |
| `app_config.h` | USBX 池 24 KB → 40 KB（5 个端点 × 4 KB） |
| `app_msc.c` | 一次 `media_read` 走一条 CMD18，不再按扇区循环 |

**`UX_SLAVE_REQUEST_DATA_MAX_LENGTH` 是 CMD18 的开关**：存储类把一次 `media_read()`
的块数算成 `min(请求, 这个值) / 块长`，它默认 512，所以永远只给 1 个块——不管你驱动
写得多好，CMD18 都不会被调用。

单块路径**必须留 CMD17**：FileX 每次只读一个扇区，如果它也走 CMD18，每条命令都要
多一次 CMD12，纯亏。

## 踩到的坑

**1. 长命令把喂狗线程饿死，看门狗复位**

`sdsoak` 第一版在 console 线程里死循环读，一次 `tx_thread_sleep` 都没有。monitor 线程
（优先级 20，唯一的喂狗者）永远拿不到 CPU，4 s 后 IWDG 复位，测量结果直接消失。

而且**只打心跳不够**：心跳是给 monitor 看的，monitor 自己不运行就没人读它。必须在
循环里真正让出 CPU。

**2. 让出的粒度选错，白丢 20 s**

第一版每 16 KB `tx_thread_sleep(1)`，一次 tick 是 10 ms：32 MB 要 2048 次 × 10 ms =
20.5 s，占测得 61 s 的三分之一。改成每 256 KB 让出一次（约 0.3 s，仍在 1.5 s 判定窗口
内）后，同样 32 MB 从 61 s 降到 43 s。

**3. DWT 的 CYCCNT 是 32 位，400 MHz 下 10.7 s 回绕**

长跑用 `DWT->CYCCNT` 计时，差值会被截断，读出来的数"错得没有规律"。长测量改用
`HAL_GetTick()`。短测量（32 KB，几十毫秒）继续用 CYCCNT，精度更高。

**4. `bytes * 1000 / us` 在 32 位下溢出**

32 MB × 1000 = 3.4e10，超出 32 位，算出来的 kB/s 是 450 而不是 770。改成 64 位，
或者干脆用"字节 / 毫秒 = kB/s"这个恒等式省掉乘 1000。

**5. CMD18 中途出错必须先 CMD12 才能抬 CS**

数据流里如果等不到 0xFE，卡还在驱动 DO；直接抬 CS 会让下一条命令读到垃圾。所以错误
路径也要先发 CMD12。

## 命令一览（阶段 8 新增）

| 命令 | 说明 |
| --- | --- |
| `sdbench` | CMD17 vs CMD18 逐字节比对 + 1/4/8 块的吞吐（DWT 计时） |
| `sdsoak [MB]` | 连续读 N MB（默认 4），报告吞吐、错误与卡是否还活着；就是它抓到了阶段 7 的卡死 |

# 阶段 9：介质所有权切换——让主机也能写卡

阶段 7/8 的 U 盘是只读的。这一阶段把卡的所有权显式化，让主机在需要时能**写**，
同时保证任何时刻只有一个 FAT 写者。

## 为什么必须做状态机

FileX 和主机都会缓存 FAT 和目录扇区。让他们同时写同一个卷，丢掉的目录项不会立刻报错，
而是过几分钟在主机侧表现成"文件不见了""目录大小不对"。所以：

- **读**可以重叠：`app_sdspi` 在块级串行化，读不会移动 FAT 扇区（阶段 7 已验证，
  边采集边读卡 `drops=0 media_err=0`）；
- **写**必须互斥：主机的 bulk-only 写和 FileX 的写永远不能同时发生。

## 两个状态

```
        media host                                    media fw [force]
  ┌──────────────────┐                            ┌──────────────────┐
  │   APP_MEDIA_FW   │ ─────────────────────────► │  APP_MEDIA_HOST  │
  │ FileX 挂载、写 CSV│                            │ FileX 卸载、LUN 可写│
  │ LUN 只读          │ ◄───────────────────────── │ 板上不碰卡        │
  └──────────────────┘        拔线（自动收回）        └──────────────────┘
```

`media host` 依次做四件事，任何一步失败都**保持原状**：

1. 若采集在跑 → `app_acq_stop()`，并在日志里说明；
2. `app_acq_set_target(0)` 把 writer 切到 RAM 盘（否则误启动的采集会往已卸载的卷里写）；
3. `app_fxsd_unmount()`（`fx_media_close`，刷盘 + 关卷）；
4. 把 LUN 的 `read_only_flag` 置 0，**并重新枚举**（见坑 2）。

`media fw` 反过来：LUN 先变只读 → `app_fxsd_mount()` → 采集目标切回 SD。
**主机还连着时会拒绝**（返回 -2），因为主机可能还有脏缓存；`media fw force` 才硬来。

## 自动收回：拔线即归还

主机的 MSC deactivate 回调只置一个 `pending_reclaim` 标志，真正的挂载由 monitor 线程做
（挂载会阻塞，不能在 USB 线程里干）。收回的条件是三个同时成立：

```
pending_reclaim && owner == HOST && host_enumerated && !usb_connected && 过了抑制窗口
```

`host_enumerated` 和抑制窗口都是为了把自己触发的重枚举和"用户拔线"区分开，见坑 1。

## 实测（真板子）

```
media host  →  media: stopping capture for the handover
                media: card handed to the host (FileX unmounted, LUN writable)
                media: re-enumerating so the host re-reads the write-protect bit
                media host rc=0
$ cat /sys/block/sdg/ro
0                                             ← 主机侧可写
$ echo "hello from host" > /media/aijun/1234-5678/host_test.txt
WRITE OK
media fw force → media: card back with FileX, LUN read-only
SD f=host_test.txt size=48                    ← FileX 读到了主机写的文件
hello from host Sat 12 Dec 2026 11:03:10 AM EST
media: auto-reclaim t=17706                   ← 模拟拔线，自动收回
```

往返完整：**主机写 → 板子读**，说明两边的 FAT 视图是一致的。收回后再跑 `soak`：
`soak PASS windows=99 ... drops=0 media_err=0`，日志继续写 `LOG0001.CSV`。

主机还连着时 `media fw`（不带 force）：

```
media: host is still attached; eject it first, or 'media fw force'
media fw rc=-2
```

主机持有卡期间，板上动卡的命令一律拒绝：

```
> ls
'ls' unavailable: the card is handed to the host (media fw)
```

## 改了什么

| 位置 | 改动 |
| --- | --- |
| `app_media.c/h`（新） | 所有权状态机、抑制窗口、自动收回、报告 |
| `app_sdspi.c` | 新增 `sd_write_multi()`（CMD25 + 每块前等 busy + 停止令牌）；块级互斥保护 |
| `app_msc.c` | 写通路按所有权放行（否则回 `DATA PROTECT WRITE`）；`app_msc_set_writable()` 翻 LUN 只读位；activate/deactivate 通知所有权模块 |
| `main.c` | `media` / `media host` / `media fw [force]`；主机持有卡时拦截 12 个动卡命令；monitor 里跑 `app_media_service()` |

## 踩到的坑

**1. 自己的重枚举被当成"拔线"，状态立刻翻回来**

`media host` 完成后要重新枚举（为了刷新主机的写保护缓存），而拉低 D+ 上拉 200 ms
在 deactivate 回调看来和拔线一模一样，于是自动收回立刻执行——`media` 报告
`transitions=2`，卡又回到 firmware 手里。

修法两层：

- `suppress_detach_until`（8 s）：我们自己发起的重枚举期间忽略 detach；
- `host_enumerated`：必须**先看到主机完成枚举**（MSC activate），之后的 detach 才算真拔线。
  光有抑制窗口不够——主机枚举要好几秒，期间会多次总线复位，8 s 也可能被穿透。

**2. 主机把写保护位缓存在枚举时读的那次 MODE SENSE 里**

只翻 LUN 的 `read_only_flag` 不够，主机已经记成只读了，`/sys/block/sdg/ro` 还是 1。
所以两个方向的切换都要重新枚举一次，主机才会重新读 MODE SENSE。

**3. 挂载搬到了 monitor 线程的栈上**

自动收回在 monitor（优先级 20）里跑 `fx_media_open`，栈高水位从 720 涨到 **944/1024**，
只剩 80 字节。栈金丝雀没报警，是因为还没溢出——这种"差一点"最容易在加个局部变量后
才炸。`MONITOR_STACK_SIZE` 已从 1024 提到 3072，实测 944/3072。

**4. CMD25 每块之前必须等卡不再 busy**

多块写每个令牌都要等 DO 回到高电平，否则卡会把令牌当噪声。和阶段 7 的教训一致：
**卡在编程窗口里被抬 CS 会锁死，只能断电**。所以错误路径也先送停止令牌（0xFD）、
等 busy 清、再抬 CS。

## 使用注意

- **先在主机上 eject/sync 再拔线**。和真 U 盘一样：主机还有脏缓存时拔掉，卷会不一致。
  自动收回只负责把卡拿回来，不能替主机刷缓存。
- 主机持有卡期间如果板子复位（看门狗等），FileX 会去挂载一个可能正在被写的卷。
  这属于"带电拔卡"的固有风险，不是状态机能解决的。
- 卡换过之后，`media fw` 会重新读容量（`msc_refresh_capacity` 在 status/activate 里刷新）。

## 命令一览（阶段 9 新增）

| 命令 | 说明 |
| --- | --- |
| `media` | 当前所有权、FileX 是否挂载、切换次数、写通路计数 |
| `media host` | 停采集 → 关 FileX → 卡交给主机（可写），并重新枚举 |
| `media fw [force]` | 收回归固件；主机还连着时默认拒绝 |

# 阶段 10：只用板上资源——内部三通道 + RTC 分频器自愈

结论先说：**这块板不需要任何外部芯片就能提供"被测的物理量"。** ADC3 上有三个
内部通道，封装内已经连好，一根线都不用接：

| 通道 | 测量 | 用途 |
| --- | --- | --- |
| `VREFINT` | 内部 1.21 V 基准 | 反推 **VDDA**，能看出供电跌落 |
| `TEMPSENSOR` | 芯片结温 | 机箱/板温趋势 |
| `VBAT/4` | VBAT 引脚 ×4（本板 SB52 接到 VDD） | **3.3 V 轨电压** |

（ADS1115 那类外部 ADC 的采样率上限是 860 SPS，做不了 10 kHz 采集；而板内 ADC
已经实测 98.4 % 量程、三点线性误差 ≤0.1 %，够用。）

## 新增

- `house` 命令：读三个内部通道，打印 VDDA / 结温 / VBAT 及原始码。
- 每个 CSV 的头部多三个字段，记录采集当时的电气条件：

```
#ACQ2 start=2026-12-12 13:30:01 epoch=850397401 ts=epoch_s,ms rate=10000 ch=4
      frame=500 vdda_mv=3246 temp_c=27 vbat_mv=3270
```

实测：`vdda=3247 mV  temp=28 C  vbat=3271 mV`（VDDA 与 ADC-Probe 的 3245 mV 一致）。

用 ADC3 而不是 ADC1：ADC1 的 rank 表归 DMA 环所有，改它会在采集时破坏数据；ADC3
轮询、慢速，互不影响。

## 顺手抓到一个严重的既有 bug：RTC 快了 32768 倍

写文档时发现日志时间戳出现了"2001-12-24"、"2009-07-12"这种值，一测发现 **20 秒
真实时间里走了 11 天**。读寄存器才看清：

```
BDCR=0x00008103   LSEON=1 LSERDY=1 RTCSEL=LSE RTCEN=1   ← 时钟源没问题
PRER=0x00000000   PREDIV_A=0 PREDIV_S=0                 ← 分频比是 1，不是 32768
```

也就是 RTC 以 **32.768 kHz** 在走时，所有时间戳都是垃圾。

根因：`app_rtc_init()` 只在**冷启动**分支填 `AsynchPrediv/SynchPrediv`；
热复位分支为了"保留正在走的日历"直接调 `HAL_RTC_Init()`，而这个函数只在
`INITS==0` 时才编程 PRER（此时 `hrtc.Init` 的这两个字段还是 0）。所以只要有一次
启动走到"热复位 + INITS 被清"，PRER 就被写成 0，而且**此后每次热复位都保留这个错值**
——`HAL_RTC_Init()` 看到 INITS=1 就跳过 PRER，永远不修。

修法三层：

1. **热复位分支也填 prediv**：即使 HAL 决定走初始化路径，写进去的也是正确值；
2. **每次启动校验 PRER**：与实际时钟源应有的值比较，不一致就用"写保护关 → 进初始化
   模式 → 写 PRER → 退出"的序列强制改正（`TR/DR` 不受影响，日历不丢）；
3. **报告出来**：`rtc` 现在打印 `prer=/expected=/repaired=`，不再只说"ready=1"。

```
RTC prer=0x007f00ff expected=0x007f00ff repaired=0 bdcr=0x00008103   ← 修好后
rtc: PRER=0x00000000 expected=0x007f00ff, repairing                    ← 首次修复时
```

修复后实测：30 秒真实时间对应 epoch 增量 30 s（秒取整，量化误差 ±1 s）。

**教训**：`ready=1` 只说明驱动跑起来了，不代表它跑得对。测量类代码要把"量值本身"
打出来（PRER、频率、误差），否则一个 32768 倍的错误可以安静地活好几天。

## 命令一览（阶段 10 新增）

| 命令 | 说明 |
| --- | --- |
| `house` | 板内三通道：VDDA / 结温 / VBAT（不需要任何外部器件） |

# 阶段 11：给 RTC 装电池——时间跨断电保持

阶段 5 起时间戳用的是 RTC，但那块板子没有 VBAT 电池，所以**每次断电日历就归零**。
这一阶段把它补上，并验证成功。

## 硬件改动（一次性）

UM2407 里 **SB52（VBAT）默认 ON**，意思是 STM32 的 VBAT 引脚直接连到 VDD_MCU（3.3 V）。
这个状态下接电池会出事：

- 一次性锂锰扣式电池（CR2032 那类）**不可充电**，被 3.3 V 顶住会漏液/鼓包；
- 反过来电池低于 3.3 V 时，电流会从 3.3 V 灌进电池（几乎短路）。

所以顺序必须是：

1. **断电**，在板子背面找到 **SB52**，用美工刀划断焊桥（以后想恢复，一点焊锡即可）；
2. **万用表确认**：VBAT 引脚 ↔ 3V3 引脚应该不通、SB52 两个焊盘应该开路；
3. 电池 `+` → ST morpho 排针的 **VBAT** 引脚（UM2407 标 33 号，接线前用通断确认），
   `−` → 任意 **GND**。

断开之后芯片内部的电源切换开关才会起作用：**VDD 有电时备份域由 VDD 供电（电池几乎
不带载），VDD 掉电时自动切到电池**。

## 验证（真板子，2026-12-14）

| 步骤 | 读数 | 说明 |
| --- | --- | --- |
| SB52 断开前 `house` 的 vbat | **3271 mV** | VBAT = VDD（3.3 V 轨） |
| 断开后装电池 `house` 的 vbat | **2980 mV** | VBAT 引脚 = 电池自己，SB52 确实断开了 |
| `rtc set 2026-12-14 17:06:30` | — | 写入时间 |
| **拔 USB 15 秒再插回** | `RTC ready=1 time=2026-12-14 17:08:09` | 主机当时 17:07:39，差值正好 30 s（= 设置时故意对齐的偏移），**一秒没丢** |
| 备份寄存器 | `BKP0R=0x52435431`（"RCT1"）断电后仍在 | 备份域确实由电池供电 |
| 采集时间戳 | `#ACQ2 start=2026-12-14 17:11:11 ... vbat_mv=2980` | 真日期，不再回到 2000 年 |

`repaired=0` 也说明 PRER 保持正确（阶段 10 的那个自愈机制没有再次触发）。

**电池不会因此被消耗多少**：备份域只养 RTC 和 LSE 32.768 kHz 晶振（板载 X2），典型
**几个 µA**。若发现电池几小时掉 0.1 V，说明 SB52 没断干净或接反了，应立即断开检查。

⚠️ **不要打开 H7 的 VBAT 充电功能**（PWR 里给超级电容用的），本工程没碰它，以后也别开，
否则一次性电池会被充。

## 顺带踩到的一件小事

装电池时把 SD 模块的接线碰松了。**识别方式很简单**：`sdprobe` 收到全 `0xFF`、
`SD MISO ... floating`、`sd init rc=-1 step=1`（CMD0 没应答）。重新插好即可恢复
（`sd init rc=0 ready=1 blocks=61270016`）。这也说明开机时自动回落到 RAM 盘那条
兜底逻辑是有效的——那次 `soak` 跑在 `ram` 上，没丢数据。

## 下一步

- 把 SDMMC1 接上（4 位总线 + 硬件 CRC），另一个数量级，但要重新布线；
- 或者把「时间戳跨断电保持」用于无人值守记录：配合 RTC 日历+电池，断电后继续累计。
