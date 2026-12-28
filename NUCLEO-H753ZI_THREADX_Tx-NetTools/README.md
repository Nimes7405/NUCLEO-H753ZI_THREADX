# Tx-NetTools：NetXDuo + `net` 控制台（路线 1 P1）

本工程从 [`Tx-NetXDuo`](../NUCLEO-H753ZI_THREADX_Tx-NetXDuo/README.md) 派生，在
"能 ping 通"的基础上补齐**网络可观测性**——这是 [Application_note.md](../Application_note.md)
路线 1 的 P1：

- USART3 线路控制台（中断收、行缓冲），复用 `tools/console.py`；
- `net status`：一条命令读出 IP/链路/收发/丢包/包池/ARP/UDP/ICMP/线程栈水位；
- 链路变化（拔插网线、对端重启）被 PHY 轮询发现后通知 NetXDuo IP 线程，并由回调确认；
- 从板子发起的 `net ping A.B.C.D`（ICMP echo，DWT 周期计数换算 µs）；
- 每秒一行的 monitor 状态行可用 `net log off` 静默。

## 与 Tx-NetXDuo 的差异

| 文件 | 作用 |
|---|---|
| `Core/Src/app_console.c` / `app_console.h` | USART3 控制台：互斥保护的 `con_printf`/`con_raw*`、RX 中断环形缓冲、`app_console_get_line()`、错误回调重挂接收 |
| `Core/Src/app_cmd.c` / `app_cmd.h` | 控制台线程与命令分发：`help`、`net [status]`、`net link`、`net ping`、`net log`、`threads`、`uptime` |
| `Core/Src/app_stacks.c` / `app_stacks.h` | 线程栈水位（创建线程前用 `0xEF` 填栈，扫描用过的字节） |
| `Core/Src/app_net.c` / `app_net.h` | 新增 `app_net_status_get()`、`app_net_ping()`、链路事件计数器；注册 `nx_ip_link_status_change_notify_set()` 回调；PHY 变化时调 `_nx_ip_driver_link_status_event()` 并清 ARP 动态表 |
| `Core/Src/app_eth.c` / `app_eth.h` | 新增 `app_eth_mac()` |
| `Core/Src/main.c` | 控制台初始化/线程交给 `app_console`/`app_cmd`；monitor 行可用 `monitor_log_on` 开关 |
| `Core/Src/stm32h7xx_it.c` | 新增 `USART3_IRQHandler` |
| `Core/Src/stm32h7xx_hal_msp.c` | 原样，USART3 引脚 PD8/PD9 早已配好 |
| `Makefile` | `TARGET = nettools`，增加 3 个源文件 |
| `STM32H753ZITX_FLASH.ld` | `.bss` 断言边界从 `0x24010000` 改为 `0x24020000`（见下文坑 3） |

`app_eth.c` 的 RMII 引脚、PHY 扫描、`MPU_Config()`（AXI SRAM 前 128 KB non-cacheable +
I/D-cache）、NetXDuo 6.1 + ST MAC 驱动、UDP 端口 7 回显都保持原样；NetXDuo 阶段的踩坑
（D-cache/MPU、`NX_LINK_ENABLE`、`ETH_RX_DESC_CNT`、`make flash` 后要 `reset run`）见
`Tx-NetXDuo/README.md`，这里不再重复。

## 命令

在 `tools/console.py`（或任意串口终端）里输入，固件不回显输入字符：

```
help                 this text
net [status]         IP/link/packet/pool/ARP/ICMP/stack snapshot
net link             PHY registers, speed and link transition counters
net ping A.B.C.D     ICMP echo from the board
net log on|off       periodic 1 s status line
threads              thread stack high-water marks
uptime               seconds since boot
```

`net status` 的输出（每条一行，方便 grep）：

```
net: up ip=192.168.1.220/24 gw=192.168.1.1 mac=02:00:00:75:3a:01
link: phy=up mac=up stack=up up=1 down=0 irq=22
ip: tx=9 rx=9 bytes=1437/1437 invalid=0 dropped=0 csum_err=0 tx_dropped=0
pool: free=16/24 empty_req=0 empty_susp=0 invalid_rel=0
arp: req_tx=1 req_rx=1 resp_tx=1 resp_rx=1 dynamic=1 static=0 aged=0 invalid=0
udp: tx=3 rx=3 invalid=0 dropped=0 csum_err=0 echo=3/3 port=7
icmp: sent=1 rx=1 timeouts=0 csum_err=0 unhandled=0
stack: console=1236/4096 monitor=840/2048 net=768/3072 echo=664/2048 led=420/1024 worker=420/1024
uptime: 29 s (ticks=2999, tick=100 Hz)
```

（这是复位后 15 s 做完主机 ping 与 UDP 回显的实测读数；`pool: free=16/24` 是因为
ST 驱动的 8 个接收描述符各占一个包，24 - 8 = 16，不是丢包。）

各字段：

- `link:` 里 `phy` 是 PHY 的 BSR 链路位，`mac` 是 `NX_LINK_ENABLE` 是否被 ST 驱动接受，
  `stack` 是 IP 线程回读到的链路状态（`ip` 线程经 `NX_LINK_GET_STATUS` 再查一次 PHY），
  `up/down` 是启动以来 PHY 的上升/下降沿计数，`irq` 是 `ETH_IRQHandler` 进入次数；
- `ip:` 的 `tx/rx` 是 IP 层包数，`bytes` 是 IP 层字节数（tx/rx），`invalid/dropped/csum_err/
  tx_dropped` 是 `nx_ip_info_get()` 的丢包类计数；
- `pool:` 是 NetXDuo 包池（24×1536），`empty_req/empty_susp` 非 0 说明包池曾经耗尽；
- `arp:` 是 `nx_arp_info_get()` 的请求/应答/动态/静态/老化/非法计数；
- `udp:` 是 `nx_udp_info_get()` 计数 + 端口 7 回显线程自己的收/发；
- `icmp:` 是 `nx_icmp_info_get()`（`sent/rx` 含主机 ping 与板端 `net ping`）；
- `stack:` 是各线程栈从底部算起被写过的字节数 / 分配大小，末尾出现 `OVERFLOW` 表示
  栈底第一个字节也被改了（栈溢出）；
- `uptime:` 是 `tx_time_get()` 换算的秒数。

`net link` 打印 PHY 的 BCR/BSR 原始寄存器、速率/双工和链路变化计数：

```
eth: phy_addr=0 id=0x0007c131 bcr=0x3100 bsr=0x782d
eth: link=up autoneg=complete speed=100M-full
link: up=1 down=0 stack=up irq=31
```

## 实测（2026-12-27，本板，经 ZTE 路由器 LAN 口）

接法这一轮先走路由器 LAN 口（PC `192.168.1.3` 与板子 `192.168.1.220` 都在
192.168.1.0/24），按「复位/链路恢复后等 15 s」的策略测；直连 PC 时没有下面的
3–13 s 收包窗口。

启动（线已插好，复位后）：

```
net console ready
type 'help' for commands
>
H753ZI Ethernet bring-up (ThreadX + NetXDuo)
tick = 100 Hz, SYSCLK = 400000000 Hz
eth init rc=0 (MAC up, PHY found)
eth: phy_addr=0 id=0x0007c131 bcr=0x3000 bsr=0x7809
eth: link=down autoneg=pending speed=100M-full
[    20 ms] net=wait link=down ip=0.0.0.0 tx=0 rx=0 echo=0/0 irq=0 worker=3 led=1
[  1520 ms] net=wait link=up ip=192.168.1.220 tx=0 rx=0 echo=0/0 irq=0 worker=5 led=2
net: NetXDuo up, ip=192.168.1.220
net: MAC enabled, link up
[  2530 ms] net=up link=up ip=192.168.1.220 tx=0 rx=0 echo=0/0 irq=0 worker=106 led=4
```

（无链路时同一份日志会在 `[20 ms]` 后跳到 `[5030 ms]` 才出 `net: NetXDuo up`，
原因见「踩到的坑 2」。）

复位后 15 s，主机侧：

```
$ ping -c 5 192.168.1.220
5 packets transmitted, 5 received, 0% packet loss
rtt min/avg/max/mdev = 0.129/0.140/0.148/0.006 ms
$ tools/board.sh udp
udp echo    6 B ->    6 B, match=True
udp echo   64 B ->   64 B, match=True
udp echo 1000 B -> 1000 B, match=True
$ ip neigh show 192.168.1.220
192.168.1.220 dev eno1 lladdr 02:00:00:75:3a:01 REACHABLE
```

板端 `net ping`（ICMP 由板子发起，DWT 周期换算，100 Hz tick 下也能量到 µs）：

```
> net ping 192.168.1.3
ping 192.168.1.3
ping: reply rtt=610 us
```

板端 `net link`：

```
eth: phy_addr=0 id=0x0007c131 bcr=0x3100 bsr=0x782d
eth: link=up autoneg=complete speed=100M-full
link: up=1 down=0 stack=up irq=22
```

### 拔插网线（6 次）

`net log on` 下人工拔插 6 次，串口每次都是一对：

```
net: stack reports link down
net: link down (up=1 down=1)
...
net: stack reports link up
net: link up (up=2 down=1)
```

最终 `net status`：`link: phy=up mac=up stack=up up=7 down=6 irq=40`；
链路 down 时 `arp dynamic` 被清 0（`nx_arp_dynamic_entries_invalidate()`），
链路回来后主机 ping 触发重新 ARP，`dynamic=1` 恢复；随后主机 ping 4/4、
UDP 回显 3/3、板端 `net ping` 回 `rtt=155 us`。

**注意**：经 ZTE 路由器 LAN 口时，每次链路重新 up 之后又有 3–13 s 的收包窗口
（和复位后的窗口是同一回事）：刚插回网线的第一次 ping 100% 丢、UDP 超时，
等 15 s 后全部恢复。直连 PC 没有这个窗口。

## 链路变化与恢复

`app_net.c` 的 net 线程每 200 ms 读一次 PHY 链路位（`app_eth_link_up()`）：

- 第一次看到链路 up 时发 `NX_LINK_ENABLE`（与 Tx-NetXDuo 相同）并记 `link_up_events++`；
- 之后每次链路翻转：`down` 时 `link_down_events++` 并 `nx_arp_dynamic_entries_invalidate()`
  （对端可能已经重启，下一次发包重新 ARP），`up` 时 `link_up_events++`；
- 两个方向都调 `_nx_ip_driver_link_status_event(&net_ip, 0)` 唤醒 IP 线程，
  IP 线程回读 PHY 后调用 `nx_ip_link_status_change_notify_set()` 注册的回调，
  串口上打印 `net: stack reports link up/down`，`net status` 的 `stack=` 同步更新。

## 踩到的坑

### 1. NetXDuo 6.1 的链路事件没有公开 API，ST 驱动也不上报

`_nx_ip_deferred_link_status_process()` 在 `nx_ip_link_status_change_callback == NULL`
时**直接返回**；ST 的 `nx_stm32_eth_driver.c` 只在 `NX_LINK_GET_STATUS` 里读 PHY，
从不发链路事件。所以要么自己轮询后调内部函数 `_nx_ip_driver_link_status_event()`
（`nx_api.h` 有声明），要么回调永远不触发。本工程走前者。

### 2. `nx_ip_create()` 在无链路时会卡 5 s

IP 线程（优先级 9）启动时**自己**会发 `NX_LINK_INITIALIZE` + `NX_LINK_ENABLE`
（`nx_ip_thread_entry.c`），ST 驱动的 `_nx_driver_enable()` 在
`PHY_LINK_TIMEOUT = 5000 ms` 内等不到链路就返回错误；这段时间它忙等，worker/led
线程被饿住。所以没插线时启动日志会从 `[20 ms]` 直接跳到 `[5030 ms]` 才出
`net: NetXDuo up`。接上线（约 1.5 s 协商完）就恢复成 `Tx-NetXDuo` 的 1.4–1.7 s。

### 3. 链接脚本的 `.bss` 断言只给了 64 KB，而 MPU 区域是 128 KB

`Tx-NetXDuo` 里 `ASSERT(_ebss <= 0x24010000)`，但 `MPU_Config()` 设的是
`MPU_REGION_SIZE_128KB`（`0x24000000`–`0x24020000`）。基线 `_ebss = 0x2400eeec`，
只剩 4.3 KB；本工程新增 4 个栈后 `_ebss = 0x240101dc` 就撞线了，而它其实仍在
non-cacheable 区域里。本工程把断言改成 `0x24020000` 并在注释里写明来历。
（当前 `.bss` 约 66 KB，text 约 104 KB，`-O0`。）

### 4. `con_printf()` 单行最多 199 字节

`con_printf()` 内部是 `char line[200]` + `vsnprintf`，`help` 原本一次打印 7 行被截成
200 字节；现在每行一次调用。

### 5. UART 接收错误会静默停掉控制台

`HAL_UART_IRQHandler()` 在 ORE/FE 后会结束接收且不再重挂；`HAL_UART_ErrorCallback()`
里清标志并重新 `HAL_UART_Receive_IT()`（沿用 `Tx-Acq-FileLog` 的写法）。否则一次
抖动之后控制台就只能看不能发了。

## 构建 / 烧录 / 测试

```bash
cd NUCLEO-H753ZI_THREADX_Tx-NetTools
make -j8          # -> build/nettools.elf / .bin
make flash        # 烧完内核停住，要释放
cd ..
PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-NetTools tools/board.sh run
tools/console.py  # 或 tools/board.sh serial 5
```

`tools/board.sh` 默认工程仍是 `Tx-NetXDuo`，对本工程用 `PROJ=...` 指定（绝对路径）。

PC 侧测试（经 ZTE 路由器 LAN 口时复位后有 3–13 s 收包窗口，按 15 s 等）：

```bash
sleep 15
ping -c 5 192.168.1.220
tools/board.sh udp
```

## 文件职责

| 文件 | 作用 |
|---|---|
| `Core/Src/app_eth.c` | `heth`、RMII 引脚/时钟、MDIO 扫描、`app_eth_link_up()`、`app_eth_report()`、`app_eth_mac()` |
| `Core/Src/app_net.c` | NetXDuo 初始化、UDP 回显（端口 7）、链路监视 + 链路事件、`app_net_status_get()`、`app_net_ping()` |
| `Core/Src/app_console.c` | USART3 输出/输入、`con_printf()`/`con_raw*()`、行缓冲 |
| `Core/Src/app_cmd.c` | 控制台命令与线程 |
| `Core/Src/app_stacks.c` | 线程栈水位 |
| `Core/Src/main.c` | 时钟、`MPU_Config()`、`app_eth_init()`、led/worker/monitor 线程 |
| `Core/Src/stm32h7xx_it.c` | HardFault 打印、TIM2（HAL tick）、ETH、USART3 中断 |
| `Core/Src/stm32h7xx_hal_msp.c` | HAL MSP（USART3 PD8/PD9） |
| `Core/Src/stm32h7xx_hal_timebase_tim.c` | HAL tick 在 TIM2 |
| `STM32H753ZITX_FLASH.ld` | 链接脚本 + `.bss` 断言 |
