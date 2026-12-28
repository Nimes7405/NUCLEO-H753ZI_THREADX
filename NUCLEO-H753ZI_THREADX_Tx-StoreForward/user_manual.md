# Tx-StoreForward 终端使用手册

本手册面向日常操作：编译、烧录、串口控制台、PC 端遥测接收和断链缓存实验。
工程实现、协议和格式说明见 [README.md](./README.md)。

## 0. 准备终端

打开终端后先进入仓库根目录，并定义两个环境变量：

```bash
cd /mnt/study/projects/stm32_project/NUCLEO-H753ZI/H753ZI_Applications/NUCLEO-H753ZI_THREADX
export REPO=$PWD
export PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-StoreForward
```

> 每个终端窗口的环境互相独立。新开终端需要重新 `cd` 并重新 `export`。
> 下文命令均假设已经执行了上面的两步。

## 1. 编译、查看大小、清理

```bash
cd "$PROJ"
make -j8          # 生成 build/storeforward.elf 和 build/storeforward.bin
make size         # 查看 text/data/bss 占用
make clean        # 删除 build/，准备完整重编译
```

只修改少量文件时直接 `make -j8` 增量编译即可。

也可以使用封装脚本：

```bash
"$REPO/tools/board.sh" build
```

> `board.sh` 默认操作 `Tx-NetXDuo` 工程；对本工程使用时要设置 `PROJ`，或直接进入工程目录执行 `make`。

## 2. 烧录并运行

```bash
cd "$PROJ"
make flash
```

`make flash` 通过板载 ST-LINK/OpenOCD 烧录并校验。**烧录后内核仍处于调试暂停状态**，
需要再释放内核：

```bash
"$REPO/tools/board.sh" run
```

也可以按板子上的黑色 RESET 键，或重新插拔一次 USB 供电。

使用 `board.sh` 的等价流程：

```bash
export PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-StoreForward
PROJ="$PROJ" "$REPO/tools/board.sh" build
PROJ="$PROJ" "$REPO/tools/board.sh" flash
PROJ="$PROJ" "$REPO/tools/board.sh" run
```

## 3. 串口控制台

板卡串口设备：

| 通道 | 设备 | 参数 |
|---|---|---|
| USART3（ST-LINK VCP） | `/dev/ttyACM0` | 115200 8N1 |
| USB CDC（CN13） | `/dev/ttyACM1` | 115200 8N1 |

推荐使用带本地回显的 [console.py](../tools/console.py)：

```bash
"$REPO/tools/console.py"               # 默认 /dev/ttyACM0
"$REPO/tools/console.py" /dev/ttyACM1  # 指定 USB CDC
```

控制台快捷键与注意事项：

- 固件本身不回显输入字符，因此用 `console.py` 输入命令。
- `Ctrl-E`：打开/关闭本地回显。
- `Ctrl-X`：退出控制台。
- 串口被占用时先查看并关闭占用进程：
  ```bash
  fuser -v /dev/ttyACM0
  ```
- 只想读取几秒串口日志（不交互）：
  ```bash
  "$REPO/tools/board.sh" serial 5
  ```
  注意该命令会先清空串口接收缓冲区；需要输入命令时请使用 `console.py`。

## 4. 板端常用命令

连接控制台后先输入 `help` 查看完整命令表。

### 4.1 采集与遥测

```text
acq start          # 启动 4 通道 10 kHz 采集
acq                # 查看采集统计
acq stop           # 停止采集

telem start        # 启动 UDP 遥测窗口发送
telem              # 查看遥测/socket/缓冲区统计
telem stop         # 停止遥测发送
```

### 4.2 网络与目标地址

```text
net                # 查看网络状态
net link           # 查看 PHY/MAC/链路状态
net ping 192.168.1.3

telem dest 192.168.1.3 5005   # 设置目标地址，并保存到 Flash NVM
telem buffer on               # 打开断链缓存，并保存到 NVM
telem buffer off              # 关闭断链缓存，并保存到 NVM
```

板子默认静态 IP 为 `192.168.1.220/24`，PC 侧对应网卡一般为 `192.168.1.3/24`。

### 4.3 SD、FileX 与断链缓存

```text
sd                 # SD 卡状态
sd mount           # 挂载 SD 卡
fs                 # FileX 卷信息和剩余空间
ls                 # 列出 SD 卡文件
sf                 # 断链缓存统计：pending/stored/forwarded/bad/errors
sf clear           # 删除全部 SFB*.BIN 并清空缓存统计
```

> `sd format [sectors]` 会破坏卡上的分区表；除非明确需要格式化，否则不要执行。
> 本工程默认挂载已有 FAT 卷，不自动格式化。

### 4.4 RTC 与 Flash 参数 NVM

```text
rtc
rtc set 2026-12-28 18:00:00   # 校时；TEL1 epoch 发送 RTC 的 Unix 秒（UTC）
nvm                            # 查看 Flash 参数 NVM
nvm reset                      # 擦除 NVM 两个扇区
```

`telem dest` 和 `telem buffer` 会写入 NVM，复位后仍然保留。
若需要 TEL1 的 `epoch` 表示正确的 UTC 时间，请按 UTC 设置 RTC。

### 4.5 诊断

```text
uptime
threads            # 查看各线程栈高水位
net phy down       # PHY 掉电，模拟断链
net phy up         # PHY 上电，恢复链路
```

## 5. PC 侧接收遥测

在仓库根目录运行 [telemetry_rx.py](../tools/telemetry_rx.py)：

```bash
cd "$REPO"
python3 tools/telemetry_rx.py --duration 60 --csv /tmp/windows.csv
```

常用参数：

```bash
python3 tools/telemetry_rx.py --duration 60 --csv /tmp/windows.csv   # 窗口统计 CSV
python3 tools/telemetry_rx.py --duration 60 --pcap /tmp/tel.pcap     # 保存 pcap（Wireshark 可开）
python3 tools/telemetry_rx.py --raw /tmp/frames.csv                   # 逐帧样本 CSV（体积大）
python3 tools/telemetry_rx.py --quiet --duration 60                   # 不打印每秒进度
```

接收端先启动或后启动都可以。结束（到达 `--duration` 或 `Ctrl-C`）后会打印摘要，重点查看：

- `datagrams`：收到的 UDP 报文数
- `windows`：窗口数
- `loss` / `gaps`：丢包和缺口
- `crc`：CRC 错误
- 首个 `epoch` 的 UTC 时间

## 6. 一次完整的在线测试

需要两个终端。

### 终端 A：PC 接收端

```bash
cd "$REPO"
python3 tools/telemetry_rx.py --duration 60 --csv /tmp/windows.csv
```

### 终端 B：板卡控制台

```bash
cd "$REPO"
"$REPO/tools/console.py"
```

在控制台输入：

```text
rtc
telem dest 192.168.1.3 5005
telem buffer on
acq start
telem start
```

运行约一分钟后查看：

```text
telem
acq
sf
```

停止测试：

```text
telem stop
acq stop
```

然后 `Ctrl-X` 退出控制台。

正常情况下 PC 接收端约为 `20 窗/s`，板端 `windows_dropped=0`，PC 侧应显示 0 丢包、0 缺口、0 CRC 错误。

## 7. 断链缓存实验

确保 `telem buffer on`，然后启动采集与发送：

```text
telem buffer on
acq start
telem start
```

模拟断链并观察缓存：

```text
net phy down
```

等待几秒到几十秒，窗口会写入 SD 卡的 `SFBnnnnn.BIN`。查看状态：

```text
sf
telem
```

恢复链路：

```text
net phy up
```

等待回放结束，再次查看：

```text
sf
telem
```

正常情况下 `pending` 会逐渐降到 `0`，`stored/replayed` 增加；PC 端 `telemetry_rx.py`
应保持 0 丢包、0 缺口。

> 在本测试环境中，`net phy up` 后板子很快报告链路建立，但 PC 侧 `eno1` 可能需要约 10 秒
> 才重新可 ping。回放会等待链路和 ARP/PC 路径可用，因此不要因为控制台短时间内没有
> `replaying` 输出就提前停止测试。

## 8. 检查 PC 网络

PC 收不到数据时，先检查本机网卡和板卡连通性：

```bash
ip -br addr show eno1
ping -c 4 192.168.1.220
```

PC 侧应看到 `192.168.1.3/24`。也可以在板端控制台反向检查：

```text
net
net link
net ping 192.168.1.3
```

## 9. 常见问题

| 现象 | 处理 |
|---|---|
| `make flash` 后没有启动 | 内核被暂停：执行 `"$REPO/tools/board.sh" run` 或按 RESET |
| 串口打字没有回显 | 固件不回显：使用 `"$REPO/tools/console.py"` |
| 串口打不开或被占用 | 执行 `fuser -v /dev/ttyACM0`，关闭占用串口的其他程序 |
| OpenOCD 报 `read_memory ... 0x5c001004` | 该板 ST-LINK 的常见提示，可忽略 |
| PC 收不到 UDP | 检查 PC 地址 `192.168.1.3/24`、`ping 192.168.1.220`、`telem` 目标地址及防火墙 |
| 断链后 `pending` 不下降 | 确认 `telem buffer on`、链路已恢复、PC 可 ping 通，并等待回放 |
| 想清除积压缓存 | 执行 `sf clear`，会删除全部 `SFB*.BIN` 并清空缓存统计 |

## 10. 一页速查

```bash
# 编译、烧录、运行
cd "$PROJ" && make -j8 && make flash
"$REPO/tools/board.sh" run

# 串口控制台
"$REPO/tools/console.py"

# PC 遥测接收
cd "$REPO" && python3 tools/telemetry_rx.py --duration 60 --csv /tmp/windows.csv
```

板端常用：

```text
acq start
telem start
telem dest 192.168.1.3 5005
telem buffer on
rtc
sf
nvm
net phy down
net phy up
telem stop
acq stop
```
