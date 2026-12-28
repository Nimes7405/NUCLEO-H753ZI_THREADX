# Tx-Telemetry：4 通道 10 kHz 采集窗口 → UDP 流到 PC（路线 1 P2）

本工程从 [`Tx-NetTools`](../NUCLEO-H753ZI_THREADX_Tx-NetTools/README.md)（NetXDuo + `net`
控制台 + 链路事件）派生，把 [`Tx-Acq-FileLog`](../NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog/README.md)
的采集链搬回来，去掉存储/USB，改成"窗口直接走 UDP 到 PC"：

- `TIM3 TRGO → ADC1(4 rank) → DMA1_Stream1 循环 → 8 K 样本环形缓冲`；
- sampler 线程把样本拼成 500 帧（50 ms）的**原始样本窗口**，放进 D2 SRAM 里的 16 槽
  窗口环（**零拷贝**：发送线程直接在环里读，不再复制一次）；
- telem 线程把每个窗口拆成 3 个 UDP 报文（170+170+160 帧）发到 PC（默认
  `192.168.1.3:5005`），每个报文带序号/窗口号/chunk/CRC32；
- PC 端 [`tools/telemetry_rx.py`](../tools/telemetry_rx.py) 校验 CRC、按序号报缺失、
  统计乱序/重复/抖动，落窗口统计 CSV（或逐帧 CSV）。

## 线程结构

| 线程 | 优先级 | 职责 |
|---|---|---|
| `sampler` | 5 | 抽干 DMA 环形缓冲，拼 500 帧原始窗口进窗口环，统计样本/丢窗 |
| `telem` | 6 | 取窗口 → 3 个 TEL1 报文 → `nx_udp_socket_send`，释放在环里的窗口 |
| `console` | 8 | USART3 命令（`net`/`acq`/`telem`/`threads`/`uptime`） |
| `net` | 9 (IP 线程) / 25 | NetXDuo 初始化、链路监视、UDP 回显端口 7 |
| `led` / `worker` | 10 / 12 | 心跳闪烁 / 10 ms 计数（沿用 NetTools） |
| `echo` | 15 | UDP 端口 7 回显（诊断用，保留） |
| `monitor` | 20 | 每秒一行 net 状态（`net log off` 静默） |

## 窗口协议（TEL1）

每个 UDP 报文小端序：

| 偏移 | 大小 | 字段 | 说明 |
|---|---|---|---|
| 0 | 4 | magic | `0x314C4554`（字节 `T E L 1`） |
| 4 | 1 | version | 1 |
| 5 | 1 | channels | 4 |
| 6 | 2 | frames | 本报文携带的帧数（170/170/160） |
| 8 | 4 | seq | 报文序号，每个报文 +1 |
| 12 | 4 | window | 窗口号，`acq start` 起从 0 递增 |
| 16 | 4 | t_ms | 窗口闭合时的 uptime 毫秒 |
| 20 | 4 | epoch | RTC 秒；本阶段没有 RTC，恒为 0 |
| 24 | 2 | window_frames | 整窗帧数（500） |
| 26 | 2 | chunk | 本窗口内的第几个报文（0..2） |
| 28 | 2 | chunks | 本窗口的报文总数（3） |
| 30 | 2 | flags | 0 |
| 32 | N | samples | `frames × channels × uint16`，帧内按通道 0..3 排列 |
| 32+N | 4 | crc32 | IEEE CRC-32（同 `zlib.crc32`），覆盖 header + samples |

- 单个报文最大 32 + 1360 + 4 = 1396 B < 1472 B（IP 负载上限），**不做 IP 分片**；
- 500 帧 = 170 + 170 + 160 帧 → 3 个报文，20 窗口/s × 3 = 60 报文/s ≈ 82 kB/s；
- 1 个报文丢 = 该窗口缺一块（170 或 160 帧）；3 个都丢 = 整窗缺失；
- `acq start` 会把**窗口号**重置为 0；`telem` 的 `seq` 跨重启保持递增。PC 端脚本在窗口号回到 0 时记一次 stream restart，丢包统计跨段累加。

## 命令

```
help
net [status] / net link / net ping A.B.C.D / net log on|off
acq [status]                    采集计数（windows/samples/drops/queued）
acq start|stop                  启停采集（A0..A3，500 帧窗口）
telem [status]                  UDP 流状态（目标、窗口/报文/字节/错误/序号）
telem start|stop                启停发送
telem dest A.B.C.D [port]       设目标（默认 192.168.1.3:5005）
threads / uptime
```

采集通道沿用 FileLog：**A0=PA3/INP15、A1=PC0/INP10、A2=PC3/INP13、A3=PB1/INP5**。
没接信号时读到的是浮空噪声；要验证通道映射/量程，可把 A0..A3 分别接 3V3/GND。

PC 端：

```bash
python3 tools/telemetry_rx.py --duration 60 --csv /tmp/windows.csv
python3 tools/telemetry_rx.py --raw /tmp/frames.csv     # 逐帧 CSV，体积大
python3 tools/telemetry_rx.py --duration 60 --pcap /tmp/tel.pcap  # 原始报文（DLT_RAW）
```

输出（结束时或 Ctrl-C）：

```
duration        62.0 s
datagrams       3 739  (5 119 964 bytes, 82.6 kB/s)
windows         1246 complete / 1247 expected, 1 lost (1 seen partial)
datagram loss   0 / 3 739  (0.000 %), 0 gaps
frame loss      500 / 623 500  (0.080 %)
reordered 0, duplicate 0, crc errors 0, bad length 0, bad magic 0, bad version 0
window period   mean 49.75 ms (nominal 50.0 ms), jitter mean 2.49 ms, max 30.44 ms
rate            20.09 windows/s
```

`lost` 里那 1 个是接收端在窗口中间停止（`--duration` 正好切在 chunk 之间），
不是链路丢包——`datagram loss` 那一行才是真实丢失。

## 实测（2026-12-27，本板，经 ZTE 路由器 LAN 口，复位后等 15 s）

板端命令：`net log off` → `acq start` → `telem start`（目标默认 `192.168.1.3:5005`）。

**5 分钟 soak**（`tools/telemetry_rx.py --duration 300 --quiet --csv ...`）：

```
duration        300.0 s
datagrams       18 094  (24 776 744 bytes, 82.6 kB/s)
windows         6031 complete, 1 incomplete/lost
datagram loss   0 / 18 094  (0.000 %), 0 gaps
frame loss      330 / 3 015 830  (0.011 %)
reordered 0, duplicate 0, crc errors 0, bad length 0, bad magic 0, bad version 0
window period   mean 49.74 ms (nominal 50.0 ms), jitter mean 2.52 ms, max 30.79 ms
rate            20.10 windows/s
```

（上面是脚本把全丢窗口也算进帧丢失之前的输出；那 1 个 incomplete 是接收端退出时切窗。）
同一轮结束后板端：

```
acq: running=1 windows=8079 samples=16158720 rate=10000 Hz ch=4
acq: samples_dropped=0 windows_dropped=0 windows_queued=8052 trig=4039908
telem: running=1 socket=up dest=192.168.1.3:5005
telem: windows=8062 chunks=24186 bytes=33118696 errors=0 last=0x0 seq=24186
net: ... ip: tx=24216 rx=58 invalid=0 dropped=0 csum_err=0 tx_dropped=0
pool: free=16/24 empty_req=0 empty_susp=0 invalid_rel=0
```

**流中断链**（接收端 150 s，人工拔插网线 3 次，每次插回等 10 s 以上）：

```
datagrams       6 823  (9 342 748 bytes, 62.3 kB/s)
datagram loss   2 219 / 6 823  (32.522 %), 4 gaps      ← 断链+15 s 窗口期间的缺口
frame loss      1 360 / 1 137 860
reordered 0, duplicate 0, crc errors 0, bad length 0, bad magic 0, bad version 0
rate            15.15 windows/s
```

板端同时：

```
link: phy=up mac=up stack=up up=5 down=4 irq=31728
ip: tx=31594 rx=72 ... tx_dropped=2192
arp: req_tx=9 ... resp_rx=5
telem: windows=11252 chunks=33756 bytes=46223216 errors=0 ... seq=33756
acq: samples_dropped=0 windows_dropped=0
```

- 断链期间 IP 层把 `tx_dropped` 记了 2192 个（接口 down 时 NetXDuo 直接丢，不再进驱动）；
  链路回来后 PC 端流立即恢复（PC 按序号报 4 个缺口，即 4 次中断）；
- 每次链路回来 ARP 都被清空重学（`arp req_tx` 从 1 变 9），15 s 窗口后恢复发包；
- 本阶段**不做断链缓存**（窗口照样被丢弃，因为窗口环只有 0.8 s）——那是 P3 的活。

窗口节奏：PC 实测 49.74–49.75 ms/窗（20.10 窗/s）vs 名义 50.00 ms，见坑 4。

## 与 Tx-NetTools / Tx-Acq-FileLog 的差异

| 文件 | 作用 |
|---|---|
| `Core/Src/app_acq.c` / `app_acq.h` | 采集链（来自 FileLog，去掉了 media/FileLog/ADC2/ADC3/DAC）；sampler 拼原始样本窗口进 `.telemetry` 环；`app_acq_window_peek/release` 是给发送线程的零拷贝接口 |
| `Core/Src/app_telem.c` / `app_telem.h` | TEL1 组包 + CRC32 + 分片 + UDP 发送；目标/统计；自己的 UDP socket（本地 5005）建在 NetXDuo 的 IP 实例上 |
| `Core/Src/app_net.c` / `app_net.h` | 新增 `app_net_ip_instance()` 和 `app_net_udp_send()`（从共享包池分配 → 拷贝 → 发送），其余同 NetTools |
| `Core/Src/app_cmd.c` | `net` 命令保留，新增 `acq`/`telem` |
| `Core/Src/main.c` / `stm32h7xx_hal_msp.c` / `stm32h7xx_it.c` | PLL2 → 36 MHz ADC 时钟；ADC1 四通道模拟引脚；TIM3、DMA1_Stream1 中断和 ADC 半/全完成回调；sampler 线程 |
| `Core/Inc/app_config.h` | 目标 IP/端口、chunk 帧数（170）、窗口环深度（16） |
| `STM32H753ZITX_FLASH.ld` | 新增 `.telemetry` 段（RAM_D2）、`.bss` 断言 0x24020000 |
| `Makefile` | `TARGET = telemetry`，加 `stm32h7xx_hal_adc*.c`、`app_acq.c`、`app_telem.c` |
| `tools/telemetry_rx.py` | PC 接收/校验/统计/CSV（纯标准库，仓库级工具） |

## 踩到的坑

### 1. D-cache 开着时，ADC 的 DMA 缓冲不能像 FileLog 那样放 D2 SRAM

`Tx-Acq-FileLog` 的 D-cache 是关的，所以 `acq_dma_buf` 放 `.dma_buffer`（RAM_D2）
没问题。本工程继承了 NetTools 的 `MPU_Config()`（I/D-cache 开、AXI SRAM 前 128 KB
non-cacheable），D2 SRAM 变成**可缓存**——DMA1 往 `acq_dma_buf` 写、CPU 在回调里读，
不 invalidate 就会读到旧缓存行（样本重复/卡住）。

所以 `acq_dma_buf` 放回 `.bss`（non-cacheable 区），和以太网描述符同一个待遇；
只有 CPU 访问的环形缓冲（`acq_ring` 16 KB）和窗口环（`.telemetry`，64 KB）留在 D2 SRAM。

### 2. 窗口环放不下 128 KB non-cacheable 区

16 个窗口 × 4 KB = 64 KB；`.bss` 原来 ~66 KB（NetTools），再加 DMA 缓冲、`acq_ring`
16 KB、tx 缓冲后 92 KB 左右（`_ebss = 0x24016edc`），已经接近 128 KB 上限，所以
窗口环单独开 `.telemetry (NOLOAD) >RAM_D2` 段（`size` 里它照样算进 bss 列）。

### 3. ADC 内核时钟：PLL2 36 MHz，别乱动 `HAL_RCCEx_PeriphCLKConfig()`

沿用 FileLog 的坑：`HAL_RCCEx_PeriphCLKConfig()` 会重配结构体里点到的所有 PLL，
`PLL2` 字段全零就会把 ADC 时钟打成 0（FileLog 阶段 4 踩过，采集从 50 kSPS 掉到
1.4 kSPS 且不报错）。本工程只在 `SystemClock_Config()` 里配一次 PLL2P=36 MHz。

### 4. 窗口节奏比名义值快约 0.5%

PC 端测得窗口间隔均值 49.73 ms（20.10 窗口/s），名义是 50.00 ms（10 kHz）。方向
与 Acq-Probe 的实测一致（10082 帧/s，+0.8%）。所以接收脚本的抖动按**实测均值**
算（`jitter`），与名义周期的偏差单独列在 `window period` 行里，不要当丢包。

### 5. 接收脚本的 `incomplete/lost` 有一条是结尾切窗

`--duration` 到点退出时若正在收某个窗口的 chunk 0，那个窗口算 incomplete（缺 330 帧）。
真实丢包看 `datagram loss`（按 seq 缺口统计）。

### 6. 接收端退出后板子会收到 ICMP 端口不可达

接收脚本退出后，PC 对后续 UDP 报文回 ICMP port unreachable，`net status` 里
`icmp unhandled` 会慢慢涨——不是板子的问题（`udp` 计数仍为 0 丢包）。
