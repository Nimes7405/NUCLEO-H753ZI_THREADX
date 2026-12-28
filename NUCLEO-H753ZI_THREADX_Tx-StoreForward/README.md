# Tx-StoreForward：采集 → UDP / SD 断链缓存 + Flash 参数 NVM + RTC 时间戳（路线 1 P3）

终端操作、串口命令和实验步骤见 [user_manual.md](./user_manual.md)。

本工程从 [`Tx-Telemetry`](../NUCLEO-H753ZI_THREADX_Tx-Telemetry/README.md)（P2）派生，
把 [`Tx-Acq-FileLog`](../NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog/README.md) 的 FileX/SD、
RTC 和 Flash 参数保存合进同一个工程，补上断链缓存：

- 采集链不变：`TIM3 TRGO → ADC1(4 rank) → DMA1_Stream1 循环 → 8 K 样本环`；
  sampler 拼 500 帧（50 ms）原始窗口进 D2 SRAM 的 16 槽零拷贝窗口环；
- **RTC 时间戳**：TEL1 头的 `epoch` 字段现在填 RTC 的 **Unix 秒（UTC）**
  （`app_rtc_unix_epoch()`；RTC 未设置或停在 2000-01-01 默认值时仍为 0），
  控制台 `rtc set YYYY-MM-DD HH:MM:SS` 可校时，LSE 32.768 kHz + VBAT 掉电保走时；
- **Flash 参数 NVM（EEPROM 模拟）**：Bank 2 的 sector 6/7（`0x081C0000` /
  `0x081E0000`，各 128 KB）做追加式记录 + 序号 + CRC32 + 双扇区轮换；
  `telem dest` 和 `telem buffer on|off` 都写入 NVM，复位/重新烧录（不覆盖最后两个扇区）后保留；
- **FileX/SD + NetXDuo 合体**：SPI microSD（`app_sdspi` + `app_fxsd`）挂在现有 FAT 卷上，
  不自动格式化；storage 线程启动时挂载并扫描缓存文件，未插卡时每 30 s 重试；
- **断链缓存（store-and-forward）**：链路断开或发送失败时，窗口按原样写入 4 KiB 二进制
  记录（`SFBnnnnn.BIN`，每文件 4 MB 轮转）；链路恢复并确认 **ARP/PC 路径可用** 后，
  按窗口顺序回放，live 窗口继续追加到队尾，PC 看到的是**连续序号、无缺口的同一流**。

## 线程结构

| 线程 | 优先级 | 职责 |
|---|---|---|
| `sampler` | 5 | 抽干 DMA 环，拼 500 帧窗口进窗口环（沿用 Telemetry） |
| `console` | 8 | USART3 命令（`net`/`acq`/`telem`/`rtc`/`sd`/`fs`/`ls`/`sf`/`nvm`/`threads`） |
| `net` | 9 (IP 线程) / 25 | NetXDuo 初始化、10 ms 链路监视、UDP 回显端口 7 |
| `telem` | 10 | live 发送 + SD 断链缓存/回放；**低于 IP 线程**，短突发时 TX 描述符能及时回收 |
| `led` / `worker` | 10 / 12 | 心跳 / 10 ms 计数（沿用） |
| `echo` | 15 | UDP 端口 7 回显（诊断） |
| `monitor` | 20 | 每秒状态行（`net log off` 静默） |
| `storage` | 25 | 挂载 FileX 卷、扫描 `SFB*.BIN`；无卡时 30 s 重试 |

栈水位实测（一次断链回放后）：`console=1492/4096`、`telem=1652/6144`、
`storage=1352/4096`；`_ebss=0x2401c170`（< `0x24020000` 的 128 KB non-cacheable
AXI 边界），`.telemetry`/`.dma_buffer` 在 D2 SRAM；镜像 `_etext=0x08030380`，
链接脚本断言 ROM 镜像结束 < `0x081C0000`（NVM 扇区起点）。

## TEL1 协议与 RTC 时间戳

协议格式与 P2 相同（32 B 头 + samples + 4 B CRC32，170+170+160 帧/窗），只有
`epoch` 字段从恒 0 变为：

```
epoch = app_rtc_unix_epoch()   // Unix 秒（UTC）；RTC 未 ready/未校时 = 0
```

- `app_rtc` 内部仍按 `2000-01-01` 起算（与 FileLog/AutoLog 兼容），对外加
  `946684800` 得到 Unix 秒；`rtc` 命令显示 2000 基准 epoch，`rtc set` 后
  `app_rtc_unix_epoch()` 生效。
- PC 端 [`tools/telemetry_rx.py`](../tools/telemetry_rx.py) 的 CSV `epoch_s` 列即 Unix 秒，
  结束时额外打印 `first epoch ... (YYYY-MM-DD HH:MM:SS UTC)`。
- 断链回放时 `seq` 继续递增（失败/丢弃的发送不消耗 `seq`），窗口按原顺序补齐，
  所以 PC 统计应为 **0 datagram loss / 0 gaps / 0 frame loss**。

## Flash 参数 NVM

- 位置：STM32H753 双 Bank，Bank 2 sector 6/7（`0x081C0000`、`0x081E0000`，128 KB/扇区）。
  链接脚本 `STM32H753ZITX_FLASH.ld` 增加
  `ASSERT(LOADADDR(.data)+SIZEOF(.data) <= 0x081C0000, ...)` 保证镜像不压到 NVM。
- 记录：32 字节 Flash word（256-bit），小端：

| 偏移 | 字段 | 说明 |
|---|---|---|
| 0 | magic | `0x314D564E`（"NVM1"） |
| 4 | version | 1 |
| 8 | seq | 单调递增序号，每次保存 +1 |
| 12 | dest_ip | 遥测目标 IP（host byte order） |
| 16 | dest_port | 目标端口 |
| 20 | flags | bit0 = 离线缓存使能（`APP_NVM_FLAG_BUF_ENABLE`） |
| 24 | reserved | 0 |
| 28 | crc32 | 前 28 字节的 IEEE CRC-32 |

- 保存策略：当前活动扇区顺序找第一个全 `0xFF` 的 32 B 槽写入；扇区写满后擦除另一个
  扇区（只含更旧记录）并把新记录先写到新扇区，掉电时旧扇区仍是最新有效副本。
- 启动扫描两个扇区，取 CRC 有效且 `seq` 最大的记录；无有效记录时用默认
  `192.168.1.3:5005`、flags=1。
- **D-cache**：编程/擦除后按地址失效对应缓存行/整个扇区再回读校验（否则校验读到旧缓存）。
- 控制台：`nvm` / `nvm status` 查看；`nvm reset` 擦除两个扇区并恢复默认（同时更新 telem 目标）。

实测：`telem dest 192.168.1.3 5005` → `nvm valid=1 seq=1`，复位后仍 `seq=1`；
`nvm reset` 后 `erases=2 valid=0`，再次保存 `seq=1`；`telem buffer off/on` 的 flags 也持久化。

## SD / FileX

- SPI1 microSD（与 FileLog 相同的接线）：`SCK=PA5`、`MISO=PA6`、`MOSI=PB5`、
  `CS=PD14`；初始化 781 kHz，数据 6.25 MHz（PLL1Q 200 MHz / 32）。
- `app_sdspi_lock_init()` / `app_fxsd_system_init()` 在 `tx_application_define()` 创建
  mutex；FileX 在 Cube 包里默认是 `FX_SINGLE_THREAD`，所以 **所有 FileX 调用都由
  `app_fxsd` 的递归 mutex 保护**，`app_sdspi` 底层块传输另有自己的 mutex。
- **必须先调 `fx_system_initialize()`**（在 `app_fxsd_system_init()` 里），否则
  `fx_media_open()` 直接返回 `FX_NOT_IMPLEMENTED`（rc=34，这是合并时第一个坑）。
- 不自动格式化：storage 线程启动后 `app_fxsd_mount()` 挂现有 FAT 分区（自动探测 MBR
  偏移 `part_lba=2048`）；失败只报错并重试，`sd format [sectors]` 才显式格式化。
- 为断链缓存加了持久文件句柄（`app_fxsd_wr_*` / `app_fxsd_rd_*`）：4 KiB 记录追加不再
  每条 create/open/seek/close/flush，读取也不再每记录开文件；实测 4 KiB 写 ≈ 11.3 ms、
  `fx_media_flush` ≈ 4.5 ms、4 KiB 读 ≈ 7.2 ms。
- `sd` 还保留 `net phy down|up` 这样的诊断入口：本板 LAN8742 掉电再上电后，PC 侧
  要 ~10 s 才重新可 ping（PHY 自动协商/Linux 侧链路恢复），回放前的 ping 门限会等它。

## 断链缓存（store-and-forward）

记录格式（4096 B = 8 个 SD 扇区，尾部 64 B 填 0）：

| 偏移 | 大小 | 字段 |
|---|---|---|
| 0 | 4 | magic `0x31464253`（"SBF1"） |
| 4 | 1 | version 1 |
| 5 | 1 | channels (4) |
| 6 | 2 | frames (500) |
| 8 | 4 | window index |
| 12 | 4 | t_ms |
| 16 | 4 | epoch（Unix 秒） |
| 20 | 4 | flags (0) |
| 24 | 4 | crc32（头 0..23 + samples） |
| 28 | 4 | reserved |
| 32 | 4000 | samples（500×4×u16） |
| 4032 | 64 | padding |

- 文件名 `SFB00000.BIN`（FAT 8.3，`SFB%05lu.BIN`）；每文件 4 MB（1024 条 ≈ 51 s），
  满了 `tail_idx++` 轮转；最旧文件最后一条回放成功后 `delete`，卡上不积压。
- 启动/挂载扫描：`head_idx` = 最小文件，`tail_idx` = 最大文件；尾部若有上电截断的
  半条记录（大小不是 4096 整数倍），保留完整记录但下次追加换新文件，不会错位。
- 运行时状态机（`telem` 线程）：
  1. 无 backlog 且 `app_net_link_up() && app_eth_link_up()`：窗口直接发 3 个 UDP；
  2. 链路 down（或发送失败）：把窗口写入 `SFB` 队尾；每轮循环把窗口环里积压的窗口
     全部写完，避免长回放期间 16 槽环被填满；
  3. 有 backlog：live 窗口继续追加队尾；链路恢复后先用 `net ping`（200 ms 超时，
     每秒重试）确认 ARP/PC 路径可用，再每次突发回放 4 条（4 KiB 读 + 3 报文），
     读/发在 `telem` 优先级 10 下进行，回放速度实测 ~72 条/s，净消化 ~50 条/s（> 20 窗/s 生产）。
- 为什么需要 ping 门限和优先级 10：
  - `net phy down` 后 NetXDuo 的 ARP 表被清空；链路刚 up 但 PC 侧还没 ready 时连续发
    会在 ARP 等待队列（默认仅 4 个包）溢出，`ip tx_dropped` 增长而 `send()` 仍返回成功；
  - ST MAC 驱动只有 8 个 TX 描述符，由 `net`（IP 线程，优先级 9）在发送完成回调里回收；
    `telem` 原先在优先级 6 一次突发 12 个报文会把描述符环填满，驱动返回
    `NX_DRIVER_ERROR` 丢包而 IP 层不报错——`telem` 降到 10 后 IP 线程可抢占回收，
    再配合每次最多 4 条记录突发，回放 0 丢包。
- 发送前直接查 PHY（`app_eth_link_up()`，MDIO 用 mutex 串行）补上 10 ms 轮询延迟，
  避免链路刚断的窗口被写到已断物理链路上。
- `sf` 状态：`pending`（待回放条数）、`stored/forwarded/bad/errors/bytes`；
  `sf clear` 删除全部 `SFB*.BIN`。卡不在或写失败时窗口被丢弃并计入 `telem buffer_drops`。

## 命令

```
help
net [status] / net link / net ping A.B.C.D / net log on|off
net phy down|up                  PHY 掉电/上电诊断（验证断链缓存用）
acq [status] / acq start|stop    采集控制与统计
telem [status]                   发送状态（含 buffer on/off、buffered/replayed/pending/drops）
telem start|stop                 启停发送
telem dest A.B.C.D [port]        设置目标并写入 Flash NVM
telem buffer on|off              离线 SD 缓存开关（写入 NVM）
rtc [status]                      RTC 时间（LSE/LSI，2000 基准 epoch）
rtc set YYYY-MM-DD HH:MM:SS      校时，之后 TEL1 epoch 为 Unix 秒
sd [status|mount|format [sectors]]  SPI microSD / FileX（format 默认 128 MB）
fs                                FileX 卷状态/剩余空间/驱动读写计数
ls                                列出卡上文件（含 SFB 缓存文件）
sf [status|clear]                 断链缓存状态 / 清空
nvm [status|reset]                NVM 状态 / 擦除两个参数扇区
threads / uptime
```

## 实测（2026-12-28，本板，直连 PC `192.168.1.3`）

**live + RTC epoch**（PC `tools/telemetry_rx.py --duration 38 --csv ...`，板端
`acq start` + `telem start`）：

```
duration        38.1 s
datagrams       1 815  (2 485 340 bytes, 65.2 kB/s)
windows         605 complete / 605 expected, 0 lost
datagram loss   0 / 1 815  (0.000 %), 0 gaps
frame loss      0 / 302 500  (0.000 %)
first epoch     1798480138 (2026-12-28 17:48:58 UTC)
reordered 0, duplicate 0, crc errors 0, bad length 0, bad magic 0, bad version 0
```

**断链缓存（PHY 掉电 5 s 后恢复）**：

```
板端：
sf: pending=142  （断链期间写入 142 条 ≈ 7.1 s 的数据）
telem: replay path ready (ping 166 us), draining buffer
sf: pending=35   stored=524 forwarded=489
telem: buf=on buffered=539 replayed=539 pending=0 drops=0   （结束时 backlog 清空）
acq:   samples_dropped=0 windows_dropped=0
PC：
datagrams 1 815, windows 605 complete / 605 expected, 0 lost
datagram loss 0 / 1 815 (0.000 %), 0 gaps, frame loss 0
```

**1 分钟断链 + 4 MB 文件轮转**（`net phy down` 约 60 s，PC 接收 115 s）：

```
断链中：
sf: head=0 tail=1 pending=1056   （SFB00000 写满 1024 条 4 MB，已轮转到 SFB00001）
sf: pending=1227
恢复后：
telem: replay path ready, draining buffer
sf: head=1 tail=2 pending=68  stored=2610 forwarded=2542
PC：
duration        115.2 s
datagrams       6 435  (8 811 660 bytes, 76.5 kB/s)
windows         2 145 complete / 2 145 expected, 0 lost
datagram loss   0 / 6 435 (0.000 %), 0 gaps, frame loss 0
```

（`pending` 最终清零；板端 `windows_dropped=0`，回放期间 live 窗口全部有序追加，
PC 无缺口、无 CRC/乱序/重复。）

**NVM / RTC / SD**：

```
sd: ready=1 type=sdc-v2 addressing=block mb=29917
SD fs mounted=1 part_lba=2048 total_sectors=61267967 free_mb=29890
telem dest 192.168.1.3:5005 (nvm rc=0) -> nvm valid=1 seq=1；复位后仍 seq=1
nvm reset rc=0 -> valid=0 erases=2；再保存 seq=1
RTC ready=1 source=lse(32.768kHz) time=2026-12-28 17:49:46
```

## 与 Tx-Telemetry 的差异

| 文件 | 作用 |
|---|---|
| `Core/Src/app_rtc.c` / `app_rtc.h` | 从 FileLog 搬来 LSE/LSI RTC；新增 `app_rtc_unix_epoch()`（+946684800） |
| `Core/Src/app_nvm.c` / `app_nvm.h` | Bank 2 sector 6/7 的参数 NVM（追加记录 + CRC + 双扇区轮换） |
| `Core/Src/app_sdspi.c` / `app_sdspi.h` | SPI microSD 驱动（来自 FileLog，去掉 watchdog 依赖） |
| `Core/Src/app_fxsd.c` / `app_fxsd.h` | FileX 卷 + 持久读写句柄；全部 FileX 调用加递归 mutex |
| `Core/Src/app_sfbuf.c` / `app_sfbuf.h` | 4 KiB 记录的 `SFBnnnnn.BIN` 缓存、轮转、校验与回放队列 |
| `Core/Src/app_telem.c` / `app_telem.h` | TEL1 发送重构（字段化）、NVM 目标、ping 门限、突发回放与统计扩展 |
| `Core/Src/app_eth.c` / `app_eth.h` | MDIO mutex + `app_eth_phy_power()`（`net phy down|up` 诊断） |
| `Core/Src/app_cmd.c` | 新增 `rtc`/`sd`/`fs`/`ls`/`sf`/`nvm`/`telem buffer`，NVM 保存目标 |
| `Core/Src/main.c` | NVM/RTC 初始化、storage 线程、eth/fxsd/sfbuf mutex 初始化 |
| `Core/Src/app_stacks.c/.h` | 增加 `storage` 栈水位 |
| `Makefile` | 加 FileX、HAL RTC/SPI、`app_nvm/app_rtc/app_sdspi/app_fxsd/app_sfbuf` |
| `STM32H753ZITX_FLASH.ld` | 增加镜像结束 <= `0x081C0000` 的 NVM 断言 |
| `tools/telemetry_rx.py` | `epoch` 文档改为 Unix 秒；summary 打印首窗口 UTC 时间 |

## 踩到的坑

1. **FileX 没初始化**：`fx_media_open()` 返回 rc=34（`FX_NOT_IMPLEMENTED`）因为
   `_fx_system_build_options_*` 全 0；在 `app_fxsd_system_init()` 里调用
   `fx_system_initialize()`（它会在 `tx_application_define` 里创建 FileX 定时器，必须在调度器启动前）。
2. **NVM 读回旧缓存**：H7 D-cache 开着时 `HAL_FLASH_Program`/`HAL_FLASHEx_Erase` 后直接读回
   会读到旧数据；编程后失效 32 B、擦除后失效整个 128 KB 扇区再校验。
3. **TX 描述符静默丢包**：ST MAC 驱动 8 个 TX 描述符，回放突发时 `HAL_ETH_Transmit_IT`
   返回忙，驱动释放包并返回 `NX_DRIVER_ERROR`，但 NetXDuo IP 层不检查驱动状态；
   `telem` 放在 IP 线程（9）之下（10）+ 4 条记录突发 + 直接查 PHY 解决。
4. **ARP 等待队列**：链路刚 up 就连续发，ARP 未解析，默认队列深度 4 溢出，
   `ip tx_dropped` 增长但 `send()` 仍 0；回放前用一次 200 ms 的 `net ping` 确认 ARP/PC 路径。
5. **SD 写入阻塞**：4 KiB 写入 + flush 约 15.8 ms、读取约 7.2 ms；回放与 live 追加都在
   `telem` 线程，必须每轮把窗口环里所有 live 窗口写完（否则长回放会慢于 20 窗/s 生产），
   并保持每次突发不超过 4 条与 `tx_thread_sleep(1)` 让步。
6. **读句柄的旧文件大小**：写句柄一直打开、目录项只在 `fx_media_flush` 更新；读句柄缓存的
   `fx_file_current_file_size` 可能滞后，读到 EOF 就 `rd_close` -> `rd_open` 刷新再重试。
7. **FileX 单线程模式**：Cube 包默认 `FX_SINGLE_THREAD`，所有 FileX 调用必须经
   `app_fxsd` 的递归 mutex（已覆盖 mount/unmount/format/list/report/句柄/扫描）；SD 块驱动另有
   `app_sdspi` mutex。
8. **PHY 掉电恢复慢**：本板 LAN8742 掉电再上电后板端 ~1.5 s 报 link up，但 PC 侧约 10 s
   后才重新可 ping；`net phy down|up` 只作诊断，真实拔插网线链路恢复更快，但同样有 ARP 重学。
9. **`sd format` 不自动执行**：卡上有旧日志（LOG*.CSV 等），自动格式化会毁数据；
   挂载失败只报告并按 30 s 重试，需要时手动 `sd format [sectors]`。
