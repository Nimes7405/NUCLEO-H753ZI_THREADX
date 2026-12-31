# Tx-TelemetryRel：吞吐 / 可靠性（路线 1 P4）

终端操作、串口命令和实验步骤见 [user_manual.md](./user_manual.md)。

本工程从 [`Tx-StoreForward`](../NUCLEO-H753ZI_THREADX_Tx-StoreForward/README.md)（P3）派生，
保留 P3 的采集链、TEL1 UDP 流、SPI microSD + FileX 断链缓存、Flash 参数 NVM 和 RTC
Unix 时间戳，并完成路线 1 的 **P4 吞吐/可靠性**：

- **-O2 基线**：Makefile 默认 `OPT=-O2`（仍可 `make OPT=-O0` 对照），`ver` 命令输出
  固件名、阶段、git hash（+dirty）、UTC 编译时间和编译优化级别；
- **TCP 吞吐测试**：NetXDuo 启用 TCP，板端 `app_tcpbench` 在 **TCP 5006** 提供
  sink（PC→板）/ source（板→PC）端点；PC 端 [`tools/tcp_bench.py`](../tools/tcp_bench.py)
  发送 12 B 请求、校验返回数据图案并给出吞吐；
- **自动启动（NVM 位 bit1）**：`telem auto on|off` 持久化到 Flash NVM；复位/上电后
  等链路 up，并且用一次短 ICMP ping 确认 ARP/PC 路径可用后才启动采集和发送，
  避免 ARP 未解析期间 `send()` 返回 0 但 IP 层静默丢包；
- **IWDG 监督 + 心跳**：恢复 FileLog/AutoLog 的 IWDG 方案（4 s 超时、500 ms 喂狗、
  1.5 s 心跳超时），监督 console / sampler / telem / storage / net / echo / tcp /
  worker / led 九个线程；监控线程每 100 ms 轮询心跳和栈 canary，异常时写故障记录、
  拉红 LD3 并停止喂狗；
- **故障记录**：启动读取并清除 `RCC->RSR` 复位原因；HardFault/MemManage/BusFault/
  UsageFault 统一入口把 PC/LR/xPSR/SP/R0-R3/R12/CFSR/HFSR/MMFAR/BFAR 写入 RTC
  备份寄存器（BKP1R..BKP18R，magic `FLT1`），然后由未喂的 IWDG 完成复位；下次启动
  打印记录并追加到 SD 卡 `FAULT.LOG`；`fault` / `fault clear` / `fault log` /
  `fault test` 可查看、清除、看日志和注入一次 UsageFault 验证整条路径；
- **长跑/恢复工具**：[`tools/soak.py`](../tools/soak.py)（启动/停止流、进程内接收
  TEL1、周期查 uptime 和 ping、发现复位、写出 PASS/FAIL 报告），板端 `soak [seconds]`
  自检；[`tools/link_flap_test.py`](../tools/link_flap_test.py) 循环 PHY down/up，
  等待 ping 恢复并等待 `sf pending` 回放清空；
- **双 Bank 布局（路线 2 P3 前置）**：Flash 布局定为"每个 Bank 扇区 0..5 = 768 KB
  镜像槽，扇区 6/7 = 参数 NVM"；NVM 启动时扫两个 Bank 的 6/7（共 4 个扇区）取最新，
  写固定落逻辑 Bank 2（永远不是执行 Bank），`nvm reset` 用 tombstone 顶掉换页带来的
  旧记录；新增 `swap [status|on|off]` 用 `SWAP_BANK` 选项字节切换 Bank，实测换页后
  参数不丢。

## 构建基线（同一份 P4 源码，`make size`）

| 构建 | text | data | bss | `_ebss` / ROM 结束 |
| --- | ---: | ---: | ---: | --- |
| P3 StoreForward `-O0` | 204 132 | 492 | 184 448 | — |
| **P4 `-O0`**（`make OPT=-O0`） | 241 232 | 504 | 202 576 | `_ebss=0x2401c848`, `_etext=0x08038850` |
| **P4 `-O2`**（默认） | **156 104** | 500 | 202 592 | `_ebss=0x2401c854`, `_etext=0x08023bb0` |

`-O2` 比同源 `-O0` 的 text 少 35.3%，也比 P3 的 `-O0` 小 23.5%（同时多了 TCP/基准、
watchdog 和故障记录）。AXI SRAM `.bss` 结束地址 `0x2401c854` 距 128 KB non-cacheable
边界 `0x24020000` 还有 `0x37ac`（14 252 B）；CPU-only 的采集环（16 KB）从 `.bss`
移到了 D2 SRAM 的 `.d2_cpu` 段，D2 目前使用 `.telemetry`（68 352 B，窗口环等）+
`.d2_cpu`（16 384 B）。

## 线程结构

| 线程 | 优先级 | 职责 |
|---|---:|---|
| `sampler` | 5 | 抽干 DMA 环，拼 500 帧窗口进窗口环（沿用 P3） |
| `console` | 8 | USART3 命令（新增 `ver`/`tcp`/`wdg`/`fault`/`soak`/`telem auto`） |
| `net` | 9（IP 线程）/ 25 | NetXDuo 初始化（新增 `nx_tcp_enable`）、10 ms 链路监视、UDP 回显 7 |
| `telem` | 10 | live 发送 + SD 断链缓存/回放（沿用 P3） |
| `tcp` | 11 | TCP 5006 吞吐服务（sink/source），发送按 MAC TX 环限流 |
| `led` / `worker` | 10 / 12 | 心跳 / 10 ms 计数 |
| `echo` | 15 | UDP 端口 7 回显（改为 100 ms 超时接收以便打心跳） |
| `monitor` | 20 | 100 ms 轮询 IWDG 心跳/栈 canary、喂狗、自动启动门限、每秒状态行 |
| `storage` | 25 | 挂载 FileX 卷、扫描 `SFB*.BIN`、追加 `FAULT.LOG`；无卡时 30 s 重试 |

栈水位（10 min soak 结束快照）：`console=1832/4096`、`monitor=1184/2048`、
`net=736/3072`、`echo=208/2048`、`led=140/1024`、`worker=140/1024`、
`sampler=200/2048`、`telem=1200/6144`、`storage=1812/4096`、`tcp=764/3072`。

## TCP 吞吐（端口 5006）

PC 连上后发 12 字节小端请求，板子回 16 字节 ready，再传 `length` 字节，最后回 16 字节汇总并断开：

```
请求 12 B: u32 magic=0x31544254 ("TBT1"), u32 op (0=sink/PC→板, 1=source/板→PC), u32 length
应答 16 B: u32 magic=0x31524254 ("TBR1"), u32 status (0=OK), u32 bytes, u32 elapsed_ms
```

- source 数据是固定的 1460 B 图案：流偏移 p 处为 `0xA5 ^ ((p % 1460) & 0xFF)`，PC 端逐包校验；
- sink 直接排空 socket receive queue 并计数；每次传输都有 3 s 无进展超时，对端断开不会把
  服务线程卡住 60 s；
- 发送端在调用 `nx_tcp_socket_send` 前检查 `HAL_ETH_GetTxBuffersNumber()`，保持在用
  TX 描述符 ≤ 6/8（见“踩到的坑”）；IP 线程（9）在 TX-complete 后释放描述符并抢占发送线程（11）。

实测（当前经 LAN 环境，链路 up 后，`tools/tcp_bench.py --mb 32 --rounds 2`）：

```
round 1 rx (PC->board (sink)):   32.0 MiB in 2.840 s = 11.27 MiB/s (94.5 Mbit/s), board 2854 ms, data_errors=0
round 1 tx (board->PC (source)): 32.0 MiB in 2.831 s = 11.30 MiB/s (94.8 Mbit/s), board 2840 ms, data_errors=0
round 2 rx:                      32.0 MiB in 2.840 s = 11.27 MiB/s (94.5 Mbit/s), board 2855 ms, data_errors=0
round 2 tx:                      32.0 MiB in 2.836 s = 11.28 MiB/s (94.7 Mbit/s), board 2845 ms, data_errors=0
rx mean 11.27 MiB/s (94.5 Mbit/s)  tx mean 11.29 MiB/s (94.7 Mbit/s)  data_errors=0
```

`net status` 新增 `tcp:` 行（tx/rx 包/字节、连接/断开、invalid/dropped/csum_err、重传），
`tcp` 命令显示端口状态、连接数、sink/source 次数、最近一次字节/耗时/错误和 NetXDuo TCP 计数。

## 自动启动与复位/上电

- NVM 参数 `flags`：bit0 = 离线缓存使能（`APP_NVM_FLAG_BUF_ENABLE`，默认 1），
  bit1 = 自动启动（`APP_NVM_FLAG_AUTOSTART`，默认 0）；`telem auto on|off` 修改并写入 NVM。
- 自动启动不直接“链路 up 就发”：监控线程先以 200 ms 超时 ping 遥测目标，确认 ARP/PC 路径
  可用后才调用 `app_acq_start()` + `app_telem_start()`。这样避免 ARP 未解析时 IP 层把包
  放进深度 4 的等待队列、其余静默丢弃（`ip tx_dropped` 增长而 `send()` 仍返回 0）。
- **当前测试环境经 ZTE 路由器 LAN 口**：复位后有已知的 3–13 s 收包窗口（见
  `Tx-NetXDuo/README.md`），ping 门限会等这段时间过去再开始，所以：

```
boot 0.30 s → link up 1.68 s → 每秒 “autostart: waiting for 192.168.1.3 (ping rc=0x29)”
→ 11.44 s “autostart: path ready (ping 128 us)” → 11.45 s FIRST UDP seq=0 win=0 t_ms=11320
→ 16 s 内 98 个窗口 / 294 报文，0 丢失 / 0 缺口 / 0 CRC（首批就是 window 0）
```

  在直连 PC 的拓扑上，该窗口不存在（`Tx-NetXDuo` 实测直连复位后首个 ping 回复约 2.03 s），
  门限会在首次 ping 成功（link up 后约 0.1–0.2 s）后立即放行，首批数据也在 2 s 量级。

## IWDG、心跳与故障记录

- `app_watchdog`：LSI 32 kHz，`IWDG_PRESCALER_32`、`Reload=3999` → 4.0 s 超时；监控线程
  每 100 ms 标记自身心跳、检查其他 9 个线程心跳（1.5 s 未动即判 stall）和栈 canary；
  正常时每 500 ms 喂狗，异常时记录故障、点亮红 LD3（PB14）并停止喂狗，让 IWDG 复位。
- `wdg` 命令显示超时/喂狗/心跳计数；`wdg stall <心跳名> [0|1]` 可模拟某线程停跳。
- 复位原因：`app_fault_init()` 在启动早期保存 `RCC->RSR` 并清 `RMVF`；`fault` 命令显示
  `reset: rsr=... iwdg= pin= por= sft= bor=`。
- 故障记录写入 RTC 备份寄存器（`app_rtc` 只占用 `BKP0R`；故障用 `BKP1R..BKP18R`）：
  `BKP1R="FLT1"`、kind（1=hardfault，2=watchdog，3=stack），其余存
  PC/LR/xPSR/CFSR/HFSR/MMFAR/BFAR/R0/R1/R2/R3/R12/SP/心跳号/停跳毫秒/tick；
  `BKP1R` 最后写并 `__DMB()` 保证记录有效性。
- 四个 fault handler 都在入口捕获 `EXC_RETURN` 再进入公共记录函数；记录只写备份域和
  串口（无锁、无分配），随后死循环等 IWDG 复位（复位原因保留为 IWDG1RSTF）。
- 启动时监控打印故障记录；storage 线程挂载 SD 后调用 `app_fault_log_to_sd()` 把
  `RTC 时间 rsr=0x... 故障详情` 追加到 `FAULT.LOG`，成功后清除备份 magic（RAM 副本保留
  给本次启动的 `fault` 命令查看，直到复位或 `fault clear`）。`fault log` 显示 `FAULT.LOG`
  尾部，`fault clear` 清备份记录。
- 验证（本板实测）：
  - `wdg stall telem 1`：1.5 s 打印 `WATCHDOG stall=telem no-heartbeat=1500ms`；
    约 5.1 s 后复位；重启显示 `rsr=0x04460000 iwdg=1 pin=1`、
    `fault: kind=watchdog hb=telem no-heartbeat=1500ms tick=24879ms`；`FAULT.LOG` 追加成功。
  - `fault test`（注入 `udf #0`）：HardFault 记录
    `pc=0800a340 lr=2401bf40 xpsr=61000000 sp=24004bc0 cfsr=00010000 hfsr=40000000`，
    随后 IWDG 复位；重启 `fault` 显示相同记录，`FAULT.LOG` 追加成功；
    `fault clear` 后 `fault` 为 `none`，再做一次外部复位后仍为 `fault: none`。

## 长跑与恢复测试

### PC 侧 soak（`tools/soak.py`）

```bash
# 24 h：启动/停止流，进程内接收 TEL1，每 60 s 查 uptime 和 ping，检测复位
tools/soak.py --duration 86400 --csv /tmp/soak24h.csv --report /tmp/soak24h.txt \
               --check-every 60 --quiet
tools/soak.py --duration 60           # 快速验证；PASS/FAIL 自动判定
tools/soak.py --no-console ...        # 板子已由别处启动时只收数据并做 ping 检查
```

- 判定条件：至少收到窗口；数据报丢失率 ≤ `--max-loss-pct`（默认 0.1%）；无坏/CRC 报文；
  无丢失窗口；无 datagram gap；除非 `--allow-resets`，uptime 回退即判复位失败。
- 结束前留 1.5 s 收尾窗口并先停板端再收 0.5 s，避免把截止时刻正在发送的最后一个窗口算成缺失。
- 报告包含接收端摘要、ping/uptime 检查次数、复位列表和板端 `ver`/`fault`/`acq`/`telem`/
  `net status`/`wdg` 快照。
- 实测 10 min（当前环境，`--duration 600 --check-every 60`）：

```
duration        601.5 s
datagrams       36 255  (49 645 180 bytes, 82.5 kB/s)
windows         12085 complete / 12085 expected, 0 lost (0 seen partial)
datagram loss   0 / 36255  (0.000 %), 0 gaps
frame loss      0 / 6 042 500  (0.000 %)
window period   mean 49.78 ms (nominal 50.0 ms), jitter mean 2.56 ms, max 52.84 ms
rate            20.09 windows/s
checks=9 ping_failures=0 resets=0 → result: PASS
```

- 24 h 说明：`tools/telemetry_rx.py` 的窗口间隔采样在超过 100 000 个后按 1/2、1/4… 均匀
  抽稀（`decimated 1/N`），序号的重复集合原本就有界，因此接收进程内存不会随 24 h 线性增长。
- 板端自检：`soak 10` 启动 acq+telem 运行 10 s，检查采样/窗口/发送计数不倒退、无丢样/丢窗/
  发送错误，打印 `soak PASS/FAIL` 和栈水位。实测 `soak PASS windows=200 (20.0 win/s)
  telem_windows=200 samples=399360 drops=0 windows_dropped=0 telem_errors=0 buffer_drops=0`。

### 链路抖动恢复（`tools/link_flap_test.py`）

```bash
tools/link_flap_test.py --cycles 100 --hold 1.0 --timeout 30 \
        --telemetry --clear-sf --drain-timeout 30 --csv /tmp/flap.csv
```

每轮发送 `net phy down` → 保持 `--hold` 秒 → `net phy up` → 每 200 ms ping 直到恢复，记录
恢复耗时；`--telemetry` 时同时启动 acq+telem 并接收 TEL1，每轮恢复后持续收包并轮询 `sf`
直到 `pending=0`（回放清空），最后汇总丢失/缺口/CRC。`--clear-sf` 会在开始前删除卡上的
`SFB*.BIN` 积压。

当前测试环境（经路由器 LAN 口）5 轮 `net phy` 上下电实测：
`recovered in 10.58 / 5.88 / 11.54 / 8.81 / 10.50 s`（板端 link up 约 1.5 s，其余是
路由器的 PC 侧恢复窗口），每轮 `sf pending=0` 的清空时间 5.2 / 3.2 / 5.8 / 3.7 / 5.3 s；
PC 端 `1561 complete / 1561 expected`、0 partial、4 683 个报文，
`datagram loss 0 (0.000%)`、`0 gaps`、`0 reordered/duplicate/CRC`，总耗时 75.7 s。
直连时恢复时间会更短。

## 命令

```
help
ver / version                    固件名、阶段、git hash、UTC 编译时间、-O 级别
net [status] / net link / net ping A.B.C.D / net log on|off
net phy down|up                  PHY 掉电/上电诊断（断链缓存/链路恢复测试用）
acq [status] / acq start|stop    采集控制与统计
telem [status]                   发送状态（含 buffer/autostart/replay 统计）
telem start|stop
telem dest A.B.C.D [port]        设置目标并写入 Flash NVM
telem buffer on|off              离线 SD 缓存开关（写入 NVM）
telem auto on|off                上电/复位后自动开始采集+发送（写入 NVM）
rtc [status] / rtc set YYYY-MM-DD HH:MM:SS
sd [status|mount|format [sectors]] / fs / ls
sf [status|clear]                断链缓存状态 / 清空
nvm [status|reset]               Flash 参数 NVM 状态 / 擦除
swap [status|on|off]             双 Bank SWAP_BANK 状态 / 启动另一 Bank 的镜像
tcp [status]                     TCP 5006 吞吐端点状态和 NetXDuo TCP 计数
wdg [stall <hb> 0|1]             IWDG 超时/喂狗/心跳计数；模拟线程停跳
fault [clear|log|test]           复位原因/故障记录；清记录；FAULT.LOG 尾部；注入 UsageFault
soak [seconds]                   本地采集+发送自检（默认 10 s，最大 3600 s）
threads / uptime
```

## 双 Bank 布局与 NVM（路线 2 P3 前置）

H753 是 2×1 MB 双 Bank（每 Bank 8×128 KB 扇区，`0x08000000` / `0x08100000`）。
`SWAP_BANK` 选项字节把两个 Bank 的 AXI 地址映射整体对调，程序始终链接并运行在
`0x08000000`，所以两个 Bank 用同一张布局（下文的"逻辑 Bank 1/2"就是当前映射在
`0x08000000` / `0x08100000` 的假名）：

| 扇区 | 逻辑地址 | 用途 |
|---|---|---|
| 0..5 | `0x08000000..0x080BFFFF` | 镜像槽，768 KB（链接脚本 `ASSERT` 卡住） |
| 6, 7 | `0x080C0000`, `0x080E0000` | 参数 NVM（2×128 KB，追加记录 + CRC） |

另一个 Bank 是同一张表：sector 0..5 是待升级镜像槽，sector 6/7 是 NVM 的写入对
（`0x081C0000` / `0x081E0000`，流程和记录格式见 `Tx-StoreForward/README.md`）。

- **写**固定落逻辑 Bank 2（`0x081C0000`/`0x081E0000`）：应用永远从逻辑 Bank 1
  执行，写的是另一个 Bank，所以编程/擦除不会停顿 CPU，也碰不到正在执行的镜像
  （RM0433 4.3.7：read-while-write 只在跨 Bank 时成立）。
- **读**启动时扫 4 个扇区（Bank 1 的 6/7 + Bank 2 的 6/7）取 seq 最大的有效记录。
  `SWAP_BANK` 换页后，换页前写的 `0x081C0000` 会"搬"到 `0x080C0000`，只扫写入对
  会以为 NVM 被清空。
- **`nvm reset`** 擦写入对两个扇区，再写一条 `reserved="TMST"` 的 tombstone 记录
  （seq = 当前最大 + 1）。执行 Bank 里的 NVM 扇区不擦（见踩坑 10）；tombstone 在下次
  启动扫描里压过换页带来的旧记录 → `valid=0`、参数回默认，seq 保持单调（reset 后
  第一次保存是 `最大+2`，不是 1）。
- **`swap [status|on|off]`**：`status` 打印 `FLASH_OPTCR.SWAP_BANK`（当前物理 Bank
  1/2）、镜像槽/NVM 区间，以及 `0x08100000` 处向量表（SP 在 RAM 区间、复位向量在
  镜像槽内且置 Thumb 位）是否"看起来可启动"；`swap on|off` 只在另一 Bank 通过该检查
  时才写 `SWAP_BANK_OPT`，然后自己 `NVIC_SystemReset()`（见踩坑 9）。

实测（2026-12-30，本板，`-O2`）：最终固件烧到 Bank 1 后，再把同一 `.bin` 用
`openocd ... -c "init; program build/telemetryrel.bin 0x08100000 verify; shutdown"`
写到 Bank 2（只动 sector 0..1，NVM 不动），然后：

```
# Bank 1（SWAP_BANK=0）
nvm: valid=1 seq=17 source=bank2 sector 6 @ 0x081c0000
swap: SWAP_BANK=0 active=physical bank 1 other @ 0x08100000
swap: other vector sp=0x24080000 reset=0x0802296d plausible=1
swap: SWAP_BANK_OPT=1 rc=0, resetting
# 复位后从物理 Bank 2 启动（SWAP_BANK=1）：换页前的参数还在
swap: SWAP_BANK=1 active=physical bank 2 other @ 0x08100000
nvm: valid=1 seq=17 source=bank1 sector 6 @ 0x080c0000
telem dest 192.168.1.3 5007 (nvm rc=0)
nvm: valid=1 seq=18 source=bank2 sector 6 @ 0x081c0000   # 写到非执行 Bank 的 0x081c0000
# 复位：seq=18 仍在 0x081c0000
nvm reset rc=0
nvm: valid=0 seq=19 source=bank2 sector 6 @ 0x081c0000   # tombstone 压过 0x080c0000 的 seq=17
# 复位：仍 valid=0（没有被 0x080c0000 的旧记录复活）
telem dest 192.168.1.3 5008 (nvm rc=0)
nvm: valid=1 seq=20 source=bank2 sector 6 @ 0x081c0000
# 复位：seq=20
swap: SWAP_BANK_OPT=0 rc=0, resetting
# 回到物理 Bank 1：seq=20 随物理 Bank 1 搬到 0x080c0000，仍被扫描到
nvm: valid=1 seq=20 source=bank1 sector 6 @ 0x080c0000
telem dest 192.168.1.3 5005 (nvm rc=0)
nvm: valid=1 seq=21 source=bank2 sector 6 @ 0x081c0000
```

`make size` 现在 `text 158 420 / data 500 / bss 202 600`（`swap` 命令 + NVM 双对扫描
比 P4 基线 `-O2` +2.3 KB），ROM 镜像结束 `0x08026cd0`，距 768 KB 槽顶 `0x080C0000`
还有 613 KB。`TlsNode` 的链接脚本也加了同一条 `<= 0x080C0000` 断言（它将来是 OTA 的
TLS 下载通道，镜像 291 KB，余量同样充足）。

## 与 Tx-StoreForward 的差异

| 文件 | 作用 |
|---|---|
| `Makefile` | `OPT ?= -O2` 默认；git hash/dirty、UTC 编译时间、`APP_FW_*` 宏；新增 HAL IWDG 和 `app_info/app_watchdog/app_fault/app_tcpbench` |
| `Core/Src/app_info.c` / `app_info.h` | 固件版本/构建信息与 `ver` |
| `Core/Src/app_watchdog.c` / `app_watchdog.h` | IWDG + 9 个线程心跳 + 栈 canary + `wdg stall` 诊断 |
| `Core/Src/app_fault.c` / `app_fault.h` | `RCC->RSR`、备份寄存器故障记录、`FAULT.LOG`、`fault` 命令支持 |
| `Core/Src/app_tcpbench.c` / `app_tcpbench.h` | NetXDuo TCP 5006 sink/source 端点、MAC TX 描述符限流 |
| `Core/Src/app_net.c` / `app_net.h` | 启用 TCP（`nx_tcp_enable`）、包池 24→32、`app_net_tcp_send()`、TCP 状态字段 |
| `Core/Src/app_telem.c` / `app_telem.h` | NVM autostart 位加载/查询/设置 |
| `Core/Src/app_nvm.c` / `app_nvm.h` | `APP_NVM_FLAG_AUTOSTART`（bit1）及 `APP_NVM_FLAG_VALID_MASK` 校验；双 Bank 布局：4 扇区扫描（Bank 1/2 的 6/7）、只写逻辑 Bank 2、`nvm reset` tombstone |
| `Core/Src/app_acq.c` / `app_acq.h` | 采集环移到 D2 SRAM `.d2_cpu`；sampler 心跳 |
| `Core/Src/app_eth.c` / `app_eth.h` | 新增 `app_eth_tx_buffers_in_use()` 供 TCP 限流 |
| `Core/Src/app_console.c` / `app_console.h` | 控制台线程心跳（复用原接口） |
| `Core/Src/app_stacks.c` / `app_stacks.h` | 新增 `tcp` 栈和 `app_stacks_overflow_id/first_byte/name` |
| `Core/Src/app_cmd.c` | `ver/tcp/wdg/fault/soak/telem auto` 命令，NVM flags 组合，SD 挂载后写 `FAULT.LOG`；`swap`（`SWAP_BANK` 选项字节 + 另一 Bank 向量表检查） |
| `Core/Src/main.c` | 故障初始化、监控线程 100 ms IWDG 轮询/喂狗、自动启动 ping 门限、各线程心跳 |
| `Core/Src/stm32h7xx_it.c` | 四个 fault handler 统一记录（入口捕获 `EXC_RETURN`） |
| `Core/Src/app_sdspi.c` | 长操作循环内标记控制台心跳 |
| `Core/Inc/stm32h7xx_hal_conf.h` | 使能 `HAL_IWDG_MODULE_ENABLED` |
| `STM32H753ZITX_FLASH.ld` | 增加 `.d2_cpu`（D2 SRAM）段；镜像结束 <= `0x080C0000` 断言（768 KB 镜像槽，取代原来的 `0x081C0000` NVM 断言） |
| `tools/soak.py` | 24 h 可用的 soak 编排/报告工具 |
| `tools/link_flap_test.py` | 链路抖动恢复 + store-and-forward 回放测试 |
| `tools/tcp_bench.py` | TCP 吞吐基准（sink/source、图案校验） |
| `tools/telemetry_rx.py` | 窗口间隔采样均匀抽稀，适配 24 h |

## 踩到的坑

1. **HardFault 记录里 EXC_RETURN 必须从异常入口读**：把公共记录逻辑抽成 C 函数后，
   在函数里读 `lr` 得到的是调用者的返回地址而不是 `EXC_RETURN`，`sp` 选成 MSP，备份
   寄存器里存下的是乱码（电脑上看到 `pc=<cmd_thread 结构体地址>`）。现在四个 handler
   都在入口内联 `mov r, lr` 后再调用公共函数，`fault test` 记录回到正确的
   `pc=0800a340 sp=24004c08`。
2. **TCP source 不能一次把 TX 队列打满**：ST MAC 只有 8 个 TX 描述符，驱动在
   `HAL_ETH_Transmit_IT()` 返回忙时直接 `nx_packet_transmit_release` 并返回
   `NX_DRIVER_ERROR`，NetXDuo 的 TCP 层不检查这个状态，只等 1 s 重传。1 MiB 实测曾
   跑 25 s、多发 138 个重传包。发送线程按 `HAL_ETH_GetTxBuffersNumber() <= 6` 自旋
   等描述符释放（IP 线程优先级 9 可抢占）后，32 MiB 两个方向稳定在 94.5–94.8 Mbit/s。
3. **新增 NVM flag 位要同步两处掩码**：`app_nvm_save()` 和 `nvm_record_valid()` 都只
   允许 `APP_NVM_FLAG_BUF_ENABLE`，加入 `AUTOSTART`(bit1) 后保存返回 -2、启动扫描也
   把带 bit1 的记录当无效；统一改为 `APP_NVM_FLAG_VALID_MASK` 后，`telem auto on`
   的 `flags=0x3` 才能跨复位保留。
4. **ARP 未解析时 `send()` 仍是成功**：自动启动若链路刚 up 就发，IP 层会为未解析 ARP
   建等待队列（深度 4），其余报文静默丢弃（`ip tx_dropped=563`）。因此自动启动先做
   200 ms ping 门限，和 P3 回放门限一致。
5. **当前测试链路的 3–13 s 复位收包窗口**：测试时 `eno1` 当前是 DHCP 经 `192.168.1.1`
   的 ZTE 路由器（不是 `board-direct` 的静态直连配置），复位后约 9–11 s 才能收包；
   自动启动门限会等待这段窗口，不会丢首批窗口。直连时窗口不存在。
6. **IWDG 轮询周期与栈水位**：监控线程从 1 s 改为 100 ms 轮询心跳并喂狗；30 s 无卡
   重试拆成 100 ms 片保持 storage 心跳；TCP 自旋中每 1024 次才记一次心跳，避免计数
   失真。
7. **`telemetry_rx.py` 24 h 内存**：窗口间隔列表原来无界（24 h ≈ 1.7 M 窗口）；超过
   100 000 个后均匀抽稀，`summary` 会标注 `decimated 1/N`，序号去重集合原本有界。
8. **栈溢出的名字表不是心跳表**：`app_stacks_overflow_id()` 返回的是栈数组下标
   （console/monitor/net/…），而 `hb_names` 是心跳枚举顺序（monitor/console/sampler/…），
   直接拿来索引会报错线程名；现在由 `app_stacks_name()` 取栈名，故障记录里 stack
   类型也用栈表格式化（`kind=stack name=...`）。
9. **HAL 的 `FLASH_BANK_1/2` 是"逻辑 Bank"（映射后的），不是物理 Bank**：RM0433
   表 20 里 `SWAP_BANK=1` 时 `FLASH_CR1` 指物理 Bank 2、`FLASH_CR2` 指物理 Bank 1
   （HAL 的 `HAL_FLASHEx_Erase()` 注释也写了同样的换算）。所以"固定物理 Bank"的 NVM
   要连地址和 `Banks` 一起按 `FLASH_OPTCR.SWAP_BANK` 换算；本工程选择更省事的写法：
   固定写**逻辑** Bank 2（`0x081C0000`/`0x081E0000`，永远是执行 Bank 之外的另一个），
   地址和 `FLASH_BANK_2` 都不用变。
10. **`HAL_FLASH_OB_Launch()` 不复位，`SWAP_BANK` 复位后才生效**：它只是置
    `FLASH_OPTCR.OPTSTART` 并等选项字节编程完成；此时 `FLASH_OPTSR_CUR.SWAP_BANK_OPT`
    已是新值，但实际映射用的 `FLASH_OPTCR.SWAP_BANK` 还是旧值（RM0433 4.3.13 第 4/5
    步），必须自己 `NVIC_SystemReset()`。另外 read-while-write 只在跨 Bank 时成立
    （4.3.7），执行 Bank 里的扇区不要擦——`nvm reset` 因此不擦逻辑 Bank 1 的那对
    扇区，而是写一条 seq+1 的 tombstone 记录去压过它（否则换页后旧记录会"复活"）。
11. **换页会让 NVM 记录"搬家"**：换页前写在 `0x081C0000` 的记录，换页后出现在
    `0x080C0000`（物理 Bank 2 换到了逻辑 Bank 1）。只扫写入对会以为参数丢了，
    所以启动时两对都扫；报告的 `source=bank{1,2}` 就是命中的那一对，`append=bank2`
    永远是写入对。reset 后 seq 继续递增（实测 `nvm reset` 后第一次保存是最大+2），
    不要断言 reset 后 seq 又从 1 开始。
