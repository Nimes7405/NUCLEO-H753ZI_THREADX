# NUCLEO-H753ZI ThreadX 工程使用速查

本目录下的工具用于 NUCLEO-H753ZI ThreadX 工程的编译、烧录与串口调试。

- [board.sh](./board.sh)：一条命令完成 build / flash / run / serial / ping / udp。
- [console.py](./console.py)：带本地回显的 USART3 串口终端（纯标准库）。
- [telemetry_rx.py](./telemetry_rx.py)：`Tx-Telemetry` 的 UDP 遥测接收端（TEL1 协议：
  序号/窗口/CRC32、丢包/乱序/抖动统计、窗口 CSV、可选逐帧 CSV，纯标准库）。

以下命令均以仓库根目录 `NUCLEO-H753ZI_THREADX/` 为当前目录。

## 1. 编译与烧录

```bash
# 以 Tx-Acq-FileLog 为例，先进入工程目录
cd NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog
make -j8          # 生成 build/acq_filelog.elf / .bin
make flash        # 经板载 ST-LINK 烧录并校验
```

`make flash` 结束后内核仍处于调试暂停状态，必须释放内核才会运行：

```bash
cd ..             # 回到仓库根目录
tools/board.sh run
# 或按板子上的黑色 RESET 键（B2），或拔插一次 USB 供电
```

> `board.sh` 默认操作 `Tx-NetXDuo` 工程；对其他工程需指定 `PROJ`：
>
> ```bash
> PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog tools/board.sh flash
> PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog tools/board.sh run
> ```

## 2. 串口控制台

| 通道 | 设备 | 参数 |
|---|---|---|
| USART3（ST-LINK VCP） | `/dev/ttyACM0` | 115200 8N1 |
| USB CDC（CN13） | `/dev/ttyACM1` | 115200 8N1 |

固件**不回显输入字符**，且只在启动和收到命令时输出。推荐使用带本地回显的终端：

```bash
tools/console.py                 # 默认 /dev/ttyACM0
tools/console.py /dev/ttyACM1    # 指定端口
tools/console.py --no-echo       # 不回显输入字符（只把按键送给固件）
#   Ctrl-E                       # 运行时切换本地回显（打印 [echo on/off]）
# 退出：Ctrl-X
```

回显开关：默认开（固件不回显，不开的话盲打）；`--no-echo` 关掉本地回显；
会话中按 `Ctrl-E` 随时切换（不会把这个字节发给固件）。

不使用额外工具时：

```bash
# busybox microcom：盲打后回车即可看到输出，Ctrl-X 退出
busybox microcom -s 115200 /dev/ttyACM0

# 一次性发送命令
printf 'help\r' | timeout 2 busybox microcom -s 115200 /dev/ttyACM0

# 仅监听若干秒（会先清空缓冲；空闲时无输出属正常）
tools/board.sh serial 5
```

查看启动日志：保持终端连接时按一下 RESET 键，或执行 `tools/board.sh run` 后立即读取串口。

## 3. 采集操作

在控制台（`tools/console.py`）中：

```
help                命令表
acq start           开始采集
acq                 查看统计（windows / samples / drops / media_err ...）
acq stop            停止采集并打印最终统计
ls                  文件列表
cat LOG0000.CSV     查看 CSV 内容
medium              查询当前介质（0=RAM 盘，1=microSD）
medium 0|1          切换介质（切前先 acq stop）
soak 10s            定长采集测试并自动停止
```

上电优先挂载 SD 卡，失败则回落到 RAM 盘。看门狗、USB CDC、USB MSC 等随系统自动启动。

`soak` 通过判据：`PASS`、`drops=0`、`media_err=0`、`win/s` 接近 20、`STACK` 未接近上限。

## 4. 遥测流（Tx-Telemetry）

`NUCLEO-H753ZI_THREADX_Tx-Telemetry` 把 4 通道 10 kHz 的 500 帧窗口用 UDP 发到 PC。
板子：`acq start` + `telem start`（目标默认 `192.168.1.3:5005`，可用
`telem dest A.B.C.D [port]` 改）；复位或链路刚恢复时若经 ZTE 路由器，先等 15 s。
PC：起接收端即可（先起后起都行）：

```bash
python3 tools/telemetry_rx.py --duration 60 --csv /tmp/windows.csv
python3 tools/telemetry_rx.py --raw /tmp/frames.csv     # 逐帧样本，体积很大
python3 tools/telemetry_rx.py --duration 60 --pcap /tmp/tel.pcap   # 原始报文，Wireshark 可开
# 结束/Ctrl-C 后打印：datagrams / windows / 丢包% / 帧丢失 / CRC 错误 / 抖动
# 三种输出可以同时给，各写各的文件
```

## 5. 断链缓存与 RTC（Tx-StoreForward）

`NUCLEO-H753ZI_THREADX_Tx-StoreForward` 在 Telemetry 基础上加了 FileX/SD、Flash 参数 NVM、
RTC 时间戳和断链缓存。板端常用：

```
acq start
telem start
telem dest 192.168.1.3 5005    # 写入 NVM，复位后保留
telem buffer on|off            # 断链缓存开关（写入 NVM）
rtc                             # 查看 RTC
rtc set 2026-12-28 17:50:00    # 校时；TEL1 epoch 变为 Unix 秒
sf                              # 断链缓存：pending/stored/forwarded/bad/errors
sf clear                        # 删除卡上全部 SFB*.BIN
nvm / nvm reset                 # 参数 NVM 状态 / 擦除两个扇区
sd / sd mount / fs / ls         # SD/FileX 状态、挂载、卷信息、文件列表
net phy down|up                 # 诊断：PHY 掉电/上电（验证断链缓存用）
```

- 断链时窗口写入 `SFBnnnnn.BIN`（4 KiB/条，4 MB/文件轮转）；链路恢复且 ARP/PC 路径
  可 ping 通后自动按序回放，PC 端 `telemetry_rx.py` 应继续看到 **0 缺口**，`epoch_s`
  列是 RTC 的 Unix 秒（summary 会打印首窗口 UTC 时间）。
- `sd format [sectors]` 会销毁卡上分区表，只有明确需要时才执行；默认不自动格式化。
- 验证命令（以本工程为例）：

```bash
PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-StoreForward tools/board.sh flash
PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-StoreForward tools/board.sh run
python3 tools/telemetry_rx.py --duration 38 --csv /tmp/windows.csv &
python3 tools/console.py        # acq start; telem start; rtc; sf; ...
```

`net phy down` 后 PC 侧 `eno1` 约 10 s 才重新可 ping；回放会等 ping 成功才开始，
不要因为 console 暂时没有 `replaying` 输出而提前停止测试。

## 6. 常见问题

| 现象 | 处理 |
|---|---|
| `make flash` 后无输出 | 内核未释放：`tools/board.sh run` 或按 RESET |
| 打字无回显 | 固件不回显：盲打后回车，或改用 `tools/console.py` |
| `soak` 期间命令无反应 | 控制台线程忙，等待 `soak` 结束 |
| 串口被占用 | `fuser -v /dev/ttyACM0`，退出其他终端（microcom 用 Ctrl-X） |
| OpenOCD 报 `read_memory ... 0x5c001004` | 本板 ST-LINK 固定现象，可忽略 |
| `No module named 'serial'` | 用 `tools/console.py`，或安装 `python3-serial` |
