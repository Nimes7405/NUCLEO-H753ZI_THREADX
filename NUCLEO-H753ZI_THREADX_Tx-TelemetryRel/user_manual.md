# Tx-TelemetryRel 终端使用手册

本手册面向日常操作：编译、烧录、串口控制台、PC 端遥测接收、TCP 吞吐、自动启动、
看门狗/故障记录和长跑/链路抖动测试。实现、协议和实测见 [README.md](./README.md)。

## 0. 准备终端

```bash
cd /mnt/study/projects/stm32_project/NUCLEO-H753ZI/H753ZI_Applications/NUCLEO-H753ZI_THREADX
export REPO=$PWD
export PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-TelemetryRel
```

> 每个终端窗口的环境互相独立，新开终端需要重新 `cd`、`export`。

## 1. 编译、大小、优化级别

```bash
cd "$PROJ"
make -j8            # 默认 OPT=-O2，生成 build/telemetryrel.elf / .bin
make size           # 查看 text/data/bss
make clean          # 清理 build/
make OPT=-O0        # 对照调试构建（改 OPT 前先 make clean）
```

也可以使用封装脚本：

```bash
PROJ="$PROJ" "$REPO/tools/board.sh" build
```

## 2. 烧录并运行

```bash
cd "$PROJ"
make flash           # 经板载 ST-LINK 烧录并校验；烧录后内核仍暂停
PROJ="$PROJ" "$REPO/tools/board.sh" run   # 释放内核
```

也可以按板子上的黑色 RESET 键，或重新插拔一次 USB 供电。使用 `board.sh`：

```bash
PROJ="$PROJ" "$REPO/tools/board.sh" flash
PROJ="$PROJ" "$REPO/tools/board.sh" run
```

## 3. 串口控制台

| 通道 | 设备 | 参数 |
|---|---|---|
| USART3（ST-LINK VCP） | `/dev/ttyACM0` | 115200 8N1 |
| USB CDC（CN13） | `/dev/ttyACM1` | 115200 8N1 |

推荐带本地回显的 [console.py](../tools/console.py)：

```bash
"$REPO/tools/console.py"               # 默认 /dev/ttyACM0
"$REPO/tools/console.py" /dev/ttyACM1  # 指定端口
"$REPO/tools/console.py" --no-echo     # 不回显输入字符
```

- 固件本身不回显输入字符；`Ctrl-E` 切换本地回显，`Ctrl-X` 退出。
- 串口被占用：`fuser -v /dev/ttyACM0`，关闭其他占用程序（例如残留的 `console.py`）。
- 只读若干秒串口：`"$REPO/tools/board.sh" serial 5`（会先清空接收缓冲）。

连接后输入 `help` 查看完整命令表。

## 4. 板端命令

### 4.1 版本、构建身份

```text
ver                  # fw: Tx-TelemetryRel P4 git=<hash>[-dirty] build=<UTC> opt=-O2
```

### 4.2 采集与遥测

```text
acq start
acq                  # acq: running=... windows=... samples=... samples_dropped=...
acq stop

telem start
telem                # running/socket/dest/windows/chunks/bytes/errors/seq
                     # buf=on/off buffered/replayed/pending/drops
telem stop

telem dest 192.168.1.3 5005    # 设置目标并保存到 NVM
telem buffer on|off            # 离线 SD 缓存开关（保存到 NVM）
telem auto on|off              # 上电/复位自动启动采集+发送（保存到 NVM）
```

开启 `telem auto on` 后，复位/上电时监控线程会在链路 up 后用一次短 ping 确认
ARP/PC 路径可用，再启动采集与发送；如果当前链路经过路由器，会等待路由器的
复位收包窗口（见第 8 节）。

### 4.3 网络

```text
net                            # 状态（IP/link/ip/udp/icmp/tcp/pool/arp/栈水位）
net link
net ping 192.168.1.3
net log on|off                 # 每秒状态行开关
net phy down|up                # PHY 掉电/上电诊断（断链缓存、链路恢复测试）
```

### 4.4 SD、FileX 与断链缓存

```text
sd / sd mount / fs / ls
sd format [sectors]            # 会销毁卡上分区表，非必要不要执行
sf                             # pending/stored/forwarded/bad/errors
sf clear                       # 删除全部 SFB*.BIN 并清空缓存统计
```

### 4.5 RTC 与 Flash 参数 NVM

```text
rtc
rtc set 2026-12-28 19:00:00    # TEL1 epoch 用 RTC 的 Unix 秒（UTC）
nvm / nvm reset
swap                           # SWAP_BANK / 0x08100000 处向量表是否可启动
swap on / swap off             # 写 SWAP_BANK_OPT 并复位（另一 Bank 有可启动镜像才允许）
```

`nvm` 的 `flags`：bit0=离线缓存，bit1=自动启动（`telem auto on` 后为 `0x3`）。
`nvm` 报告里的 `source=bank{1,2}` 是命中的那对 NVM 扇区（双 Bank 换页后记录会
换到另一对），`append=bank2 @ 0x081c0000` 永远是写入对。`nvm reset` 后会留一条
seq 更高的 tombstone 记录，所以 `valid=0` 但 `seq` 不回零（见 README 的"双 Bank
布局与 NVM"）。

### 4.6 TCP 吞吐端点

```text
tcp                            # listen/port/conn/sink_runs/source_runs/last/errors
```

板端在 TCP **5006** 监听；用 PC 端 `tools/tcp_bench.py` 驱动（见第 6 节）。

### 4.7 看门狗与故障记录

```text
wdg                            # iwdg timeout/feed/stall 与 9 个心跳线程计数
wdg stall telem 1              # 模拟 telem 停跳（约 5.5 s 后 IWDG 复位）
wdg stall telem 0              # 取消模拟（若还没复位）
fault                          # reset: rsr=... iwdg/pin/por/sft/bor；最后故障记录
fault log                      # 显示 SD 卡 FAULT.LOG 尾部
fault clear                    # 清掉备份域故障记录与本次 RAM 副本
fault test                     # 注入一次 UsageFault（udf #0）验证记录→IWDG→重启
```

`wdg stall` 判定：1.5 s 未收到该线程心跳后停止喂 IWDG，4 s IWDG 超时复位；
重启后 `fault` 显示 `reset: ... iwdg=1 ...` 和对应 `kind=watchdog` 记录，
`FAULT.LOG` 会追加一行。`fault test` 后重启显示 `kind=hardfault` 的 PC/LR/xPSR/SP/
CFSR/HFSR/寄存器记录。红 LD3（PB14）在心跳异常时点亮。

### 4.8 自检与线程

```text
soak 10                        # 本地 acq+telem 10 s 自检，打印 PASS/FAIL 和栈水位
threads                        # 各线程栈高水位
uptime
```

## 5. PC 侧接收 TEL1 遥测

```bash
cd "$REPO"
python3 tools/telemetry_rx.py --duration 60 --csv /tmp/windows.csv
python3 tools/telemetry_rx.py --duration 60 --pcap /tmp/tel.pcap
python3 tools/telemetry_rx.py --raw /tmp/frames.csv
python3 tools/telemetry_rx.py --quiet --duration 60
```

摘要重点看：`datagram loss`、`gaps`、`frame loss`、`crc errors`、`window period`、
`rate` 和首窗口 `epoch`（UTC）。24 h 长跑时 `window period` 行会带 `(decimated 1/N)`，
表示间隔采样已均匀抽稀以控制内存。

## 6. TCP 吞吐测试

确保板子已启动、PC 可 ping 通，然后：

```bash
cd "$REPO"
python3 tools/tcp_bench.py --mb 32 --rounds 2          # 双向各 2 轮
python3 tools/tcp_bench.py --mode rx --mb 64           # PC→板 sink
python3 tools/tcp_bench.py --mode tx --mb 64           # 板→PC source（校验图案）
```

输出每轮 MiB/s 和 Mbit/s、板端耗时和 `data_errors`。当前实测两个方向约
**94.5–94.8 Mbit/s**（100M-full 线路上限附近）。若刚复位，先等链路/收包窗口过去
（经路由器时约 10 s；直连约 2 s）。

## 7. 长跑 soak

### 7.1 自动 soak（推荐，24 h 可用）

```bash
cd "$REPO"
python3 tools/soak.py --duration 60 --csv /tmp/soak.csv --report /tmp/soak.txt
python3 tools/soak.py --duration 86400 --csv /tmp/soak24h.csv \
        --report /tmp/soak24h.txt --check-every 60 --quiet
```

- 工具会打开串口：先 `net log off`，再 `acq start`、`telem start`（如果已经在跑会忽略）；
- 进程内接收 UDP 5005，每 `--check-every` 秒 ping 板子并通过 `uptime` 检测复位；
- 结束后停流、查询板端状态、写报告，按 0.1% 丢包阈值打印 `soak PASS`/`FAIL`；
- `--keep-running` 不停止板端流；`--no-console` 不碰串口（板子已经自动/手动启动流）；
- 结束前有 1.5 s 收尾窗口，避免截止时刻最后一个窗口被算成缺失。

### 7.2 板端自检

```text
soak 60
```

启动采集+发送跑 60 s，若有丢样/丢窗/发送错误/窗口倒退则 `soak FAIL`。

## 8. 链路抖动恢复测试与断链缓存

```bash
cd "$REPO"
python3 tools/link_flap_test.py --cycles 10 --hold 1.0 --timeout 30 \
        --telemetry --clear-sf --drain-timeout 30 --csv /tmp/flap.csv
```

- 每轮 `net phy down` → 保持 → `net phy up` → 等待 PC 能 ping 通板子，记录恢复时间；
- `--telemetry` 时同时跑 acq+telem，恢复后一边接收 UDP 一边轮询 `sf`，直到
  `pending=0`（回放排空）再进行下一轮；
- 结束输出接收端 TEL1 摘要（应为 0 datagram loss / 0 gaps / 0 CRC）和总耗时；
- `--clear-sf` 开始前删除卡上的 `SFB*.BIN` 积压，正式测试建议使用清洁积压。

> 当前测试环境若经过 ZTE 路由器 LAN 口，`net phy up` 后 PC 侧约 10 s 才恢复 ping
> （板端 link up 约 1.5 s），恢复窗口内的窗口会写入 SD 缓存，恢复后按序回放；
> 直连 PC 时恢复更快。回放前板端还会等一次 ping 确认 ARP/PC 路径。

手动断链实验也可以：

```text
telem buffer on
acq start
telem start
net phy down
... 等待，sf 显示 pending 增加 ...
net phy up
... 等待 pending 降到 0，telem 的 replayed 增加 ...
```

## 9. 一次完整验收流程（示例）

```bash
# 终端 A：运行 soak（先起接收）
cd "$REPO"
python3 tools/soak.py --duration 60 --csv /tmp/soak.csv --report /tmp/soak.txt

# 终端 B（可选）：自动启动/看门狗/故障验证
"$REPO/tools/console.py"
> ver
> wdg
> fault
> telem auto on          # 写入 NVM；复位后自动启动
> wdg stall telem 1     # 观察 WATCHDOG → IWDG 复位 → 重启 fault 记录
> fault log
> fault test            # 注入 UsageFault → IWDG 复位 → 重启 fault 记录
```

## 10. 检查 PC 网络

```bash
ip -br addr show eno1
ip route
ping -c 4 192.168.1.220
```

当前工程按板子 `192.168.1.220/24`、PC `192.168.1.3/24` 配置。如果 PC 当前是
DHCP（`default via 192.168.1.1 dev eno1`），说明走的是路由器 LAN 口，会存在
复位后 3–13 s 收包窗口；切换直连静态配置可用 NetworkManager 的 `board-direct`
配置（`nmcli connection up board-direct`，需权限）。

## 11. 常见问题

| 现象 | 处理 |
|---|---|
| `make flash` 后没有启动 | 内核暂停：`PROJ="$PROJ" "$REPO/tools/board.sh" run` 或按 RESET |
| 串口打字没有回显 | 固件不回显：使用 `"$REPO/tools/console.py"` |
| 串口打不开或被占用 | `fuser -v /dev/ttyACM0`，关闭其他 `console.py`/终端 |
| OpenOCD 报 `read_memory ... 0x5c001004` | 该板 ST-LINK 常见提示，可忽略 |
| 刚复位 PC 收不到包/连接超时 | 等 10–15 s 让链路和（路由器）收包窗口过去；自动启动的 ping 门限也会等 |
| TCP source 很慢 | 确认发送端按 MAC TX 描述符限流（`tcp_bench` 应看到 ~94 Mbit/s） |
| `telem auto on` 重启后失效 | 检查 `nvm` 的 `flags` 是否 `0x3`；旧版本只允许 `0x1` 是已知坑 |
| 断链后 `pending` 不降 | 确认 `telem buffer on`、链路恢复、PC 可 ping；等待回放 |
| 想清缓存 | `sf clear`（删 `SFB*.BIN`）；`fault clear` 只清故障记录 |
| 心跳异常后板子不断复位 | 检查 `wdg` 各线程计数；`wdg stall <hb> 0` 只能在该线程尚未触发复位时取消 |

## 12. 一页速查

```bash
cd "$PROJ" && make -j8 && make flash
PROJ="$PROJ" "$REPO/tools/board.sh" run
"$REPO/tools/console.py"

# PC
cd "$REPO"
python3 tools/soak.py --duration 600 --csv /tmp/soak.csv --report /tmp/soak.txt
python3 tools/tcp_bench.py --mb 32
python3 tools/link_flap_test.py --cycles 10 --telemetry --clear-sf
```

板端：

```text
ver
acq start
telem start
telem dest 192.168.1.3 5005
telem buffer on
telem auto on
rtc
sf
nvm
tcp
wdg
fault
fault log
soak 10
net phy down
net phy up
telem stop
acq stop
```
