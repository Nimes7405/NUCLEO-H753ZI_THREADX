# NUCLEO-H753ZI Ethernet + NetXDuo（阶段 12）

SD 卡那条线（4 位总线、卡的所有权切换）先停下来了，这里开一个新方向：
把 NUCLEO-H753ZI 板载的以太网（RMII + LAN8742A PHY + RJ45 CN14）跑通，
并在上面架起 NetXDuo，为后面"把采集数据流到 PC"做准备。

## 这条工程证明了什么

| 检查项 | 结论 |
|---|---|
| MAC/DMA | `HAL_ETH_Init` 成功，描述符在 AXI SRAM 里，8 收 8 发 |
| PHY | MDIO 扫描到 addr 0，ID `0x0007c131`（LAN8742A rev 1），BCR `0x3000` |
| 链路 | 上电约 1.7 s 后 BSR bit2 置位，自协商到 100M-full |
| NetXDuo | 6.1（来自 H5 包）+ ST 的 `nx_stm32_eth_driver` + `lan8742` PHY 驱动，H7 HAL 上一字不改 |
| 网口 | 静态 IP `192.168.1.220/24`；目前板子直连 PC（PC `192.168.1.3/24`，以太网口不设默认路由） |
| ARP + ICMP | 主机 `ping` 5/5 通，RTT 0.135–0.775 ms；直连时复位后约 2.0 s 即开始正常收包 |
| UDP | 端口 7 回显：12/64/1000 字节整包往返，板端计数器 `echo=7/7` 对得上 |
| 观察手段 | 串口（USART3 / ST-LINK VCP）+ 主机 `ping` / UDP |

## 硬件

板载 U15 = LAN8742A，25 MHz 晶振 X4 给它，它反过来把 50 MHz RMII_REF_CLK 送到 PA1，
所以 MCU 这边不需要配 RMII 时钟源。相关焊桥（SB57/64/72/36/29/30/27/31、JP6、SB74）
出厂就是 RMII 配置，不用动。

| 信号 | 引脚 | 信号 | 引脚 |
|---|---|---|---|
| REF_CLK | PA1 | MDIO | PA2 |
| CRS_DV | PA7 | MDC | PC1 |
| RXD0 | PC4 | RXD1 | PC5 |
| RXER | PG2 | TX_EN | PG11 |
| TXD0 | PG13 | TXD1 | PB13 |

全部 AF11。引脚与 USB / SD / ADC 那套都不冲突，CN13 的 USB 可以不插。
ETH 中断放 NVIC 优先级 6（ThreadX 占了 15，HAL tick 是 12）。

## 实测（2026-12-14，本板）

串口：

```
H753ZI Ethernet bring-up (ThreadX + NetXDuo)
tick = 100 Hz, SYSCLK = 400000000 Hz
eth init rc=0 (MAC up, PHY found)
eth: phy_addr=0 id=0x0007c131 bcr=0x3000 bsr=0x7809
eth: link=down autoneg=pending speed=100M-full
[    10 ms] net=wait link=down ip=0.0.0.0 tx=0 rx=0 echo=0/0 irq=0 worker=3 led=1
[  1470 ms] net=wait link=up ip=192.168.1.220 tx=0 rx=0 echo=0/0 irq=0 worker=8 led=2
net: NetXDuo up, ip=192.168.1.220
net: MAC enabled, link up
[  2500 ms] net=up link=up ip=192.168.1.220 tx=0 rx=0 echo=0/0 irq=0 worker=111 led=4
[ 16480 ms] net=up link=up ip=192.168.1.220 tx=7 rx=7 echo=3/3 irq=28 worker=1505 led=32
```

（`tx`/`rx` 是 IP 层收发计数，`echo` 是 UDP 回显的收/发，`irq` 是 `ETH_IRQHandler` 进入次数。）

主机：

```
$ ping -c 5 192.168.1.220
5 packets transmitted, 5 received, 0% packet loss
rtt min/avg/max/mdev = 0.135/0.266/0.775/0.254 ms
$ ip neigh show 192.168.1.220
192.168.1.220 dev eno1 lladdr 02:00:00:75:3a:01 REACHABLE
```

UDP 回显（第一个包常常丢，那会儿主机还在为 192.168.1.220 做 ARP，之后稳定）：

```python
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); s.settimeout(2.0)
s.sendto(b"A" * 1000, ("192.168.1.220", 7))
print(len(s.recvfrom(2048)[0]))     # 1000
```

## 已定位：复位后最初几秒收不到包（ZTE 路由器 LAN 口）

现象：复位后有一段时间（经路由器时实测约 3–13 s，不稳定）板子完全收不到帧，
`irq=0`、`rx=0`，同一个包等几秒再发就能收到；这段时间 MAC/PHY 寄存器看起来都对：

- `MACCR = 0x3830e003`（RE/TE 已置位，DM=1、FES=1 即 100M 全双工）
- `MACPFR = 0`（完美过滤，`MACA0 = 02:00:00:75:3a:01`）
- `DMACRCR = 0x00200c01`（SR 已置位，RBSZ = 1536），`DMACIER = 0x0000d0c1`
- 8 个 RX 描述符都是 `DESC3 = 0xc1000000`（OWN/BUF1V/IOC），缓冲区地址有效
- PHY 侧 `BCR = 0x3100`、`BSR = 0x782d`（link up、autoneg complete）从 1.5 s 起就没变过

**结论：板子直连 PC 时没有这个窗口；经 ZTE 路由器 LAN 口时才有。** 所以现在先
走直连静态 IP：板子 `192.168.1.220/24`，PC 网口 `192.168.1.3/24`，PC 这边
只在以太网口加这条直连路由，不设默认路由（默认出口继续走 WiFi/其他网卡）。

排查依据（2026-12-16，SWD 读寄存器/临时注入 TX 描述符，不改固件）：

- 主机确实在发：窗口内 199 个 ping 对应主机 `tx_packets` +216，`tx_errors=0`、
  `tx_dropped=0`，邻居 `REACHABLE`；同期板子 `MMCRUPGR=0`、CRC/对齐错误为 0。
- 板子接收链路本身正常：窗口内用 PHY loopback / MAC loopback 注入一帧，
  `MMCRUPGR`、`MMCTPCGR`、`irq` 都会增加；`MACA0` 过滤寄存器在窗口内也是对的。
- 板子发送正常：窗口内注入 50 帧发往主机，主机 `rx_packets` 正好 +50。
- 且板子在窗口内发任意一帧（换源 MAC、不存在的目的 MAC 均可），约 0.2 s 后
  主机→板子的接收就立即恢复；据此判断是外部 LAN 口/接收侧状态，不是
  MAC/DMA/NetXDuo（此前试过的补写 `DMACRDTPR`、`nx_icmp_ping()` 逼发送均无效）。
- 换 ZTE 路由器另一个 LAN 口无效：复位后首个回复仍在 +10.23 s / +11.64 s，
  还有一轮 12 s 内 0 回复。
- 直连 PC 对照（3 轮复位）：链路约 1.45 s up，首个回复都在复位后约 **2.03 s**
  （之前排队的 ping 一起返回），之后 5 包/秒连续回复，最大间隔 0.21 s，没有
  3–13 s 的断收窗口。

如果以后必须经路由器使用，再查 ZTE 路由器 LAN 口的 STP/RSTP、EEE/绿色节能/
端口节能、端口隔离和端口安全/MAC 学习设置，或更换路由器；当前先按直连方式工作。

## 踩到的坑

### 1. D-cache 关着时调 `SCB_InvalidateDCache_by_Addr()` 会 HardFault

ST 的 NetXDuo 网卡驱动在收包回调里对缓冲区做 cache 维护
（`nx_stm32_eth_driver.c:2323` → `invalidate_cache_by_addr`）。这个宏在
`nx_stm32_eth_driver.h` 里按 `__DCACHE_PRESENT == 1U` 展开，Cortex-M7 正好满足，
于是编进了真正的 `SCB_InvalidateDCache_by_Addr()`。

本工程继承自 ThreadX bring-up，`SCB->CCR` 里 **DC = 0（D-cache 没开）**，
（当时临时加的逐步打印）打完 `net: step 1 (packet pool) ok` 之后立刻挂：

```
!HARDFAULT
 pc=08011d6a lr=0800b055 xpsr=21000000 sp=2400cd30
 r0=00000000 r1=240031f4 r2=e000ed00 r3=24003074 r12=00000000
 cfsr=00000400 hfsr=40000000 mmfar=00000000 bfar=00000000
```

`cfsr=0x400` = IMPRECISERR（不精确总线错误），`hfsr=0x40000000` = FORCED；
`r2=0xE000ED00` 是 SCB 基址、`r3` 正是循环里的 `op_addr` —— 出错点落在
invalidate 的 `SCB->DCIMVAC` 循环里。定位过程：

1. 在自己代码里对同一个包调 `SCB_InvalidateDCache_by_Addr(…)`：**第一个包没事，
   第二个包挂**；对整个包池（39 KB）扫一次也挂 —— 说明和地址无关，和这条指令本身有关。
2. 把驱动头里的 cache 宏临时改成空（`#if 0`）：立刻能起，`net: MAC enabled, link up`、
   `net: up`，证明问题 100% 在这条 cache 维护指令上，不在协议栈。
3. 只加一句 `SCB_EnableDCache()`：扫描不再挂，但**接下去 `nx_packet_allocate` 拿到
   垃圾指针**（`r3=0x58d8c305`，`cfsr=0x01000000` UNALIGNED）—— 池子变成可缓存后，
   驱动那句"只 invalidate 不 clean"把 CPU 刚写进去的包头脏行**丢掉了**。

**修法（`main.c` 的 `MPU_Config()`）**：用 MPU 把 AXI SRAM **前 128 KB** 设成
Normal / non-cacheable，然后把 I-cache、D-cache 都打开。

- 描述符（`0x240014fc`）和 NetXDuo 包池（`0x240025b0`）、ARP 缓存、各线程栈都在这一块里
  （目前 `_ebss = 0x2400eee8`，余 4 KB）；
- DMA 与 CPU 直接看同一份内存，不需要任何 cache 维护；
- 驱动那几句 invalidate 打在这块内存上变成 no-op，不再触发未定义行为；
- 链接脚本里加了
  `ASSERT(_ebss <= 0x24010000, "bss outgrew the non-cacheable MPU region")`，
  以后 .bss 涨出去会在链接时报错，而不是运行时出怪事。

### 2. `nx_ip_create()` 不会去 enable 链路

`NX_LINK_ENABLE` 是 NetXDuo 的 IP 线程在 `nx_ip_thread_entry()` 里发的，不是
`nx_ip_create()`。而 ST 驱动的 `_nx_driver_enable()` 会等 PHY 报 link
（`PHY_LINK_TIMEOUT = 5000 ms`）才置 MAC，所以：

- 启动时 PHY 还没协商完（本板约 1.7 s），第一次请求会失败；
- `app_net.c` 里专门一个循环：PHY 报 link up 之后自己补一发
  `nx_ip_driver_direct_command(&net_ip, NX_LINK_ENABLE, &actual)`，
  之后 `net=up` 才算真起来。

顺带一提：这一步是 IP 线程（优先级 9）里的忙等，启动头 2 s 里 monitor 线程（20）
会被饿住，日志上表现为 `[10 ms]` 之后直接跳到 `[1690 ms]` —— 正常。

### 3. `ETH_RX_DESC_CNT` 有两份定义

`app_eth.c` 原来自己写了 `#define ETH_RX_DESC_CNT 8U`，而 `stm32h7xx_hal_conf.h`
里是 4，编译期 `redefined` 警告，运行期 HAL 按 4 建环、我们自己按 8 建数组 ——
现在统一用 hal_conf 的 8，`app_eth.c` 不再重复定义（HAL 的
`ETH_DMARxDescListInit()` 和 `ETH_UpdateDescriptor()` 都是按这个数字建环的）。

### 4. `make flash` 之后 CPU 没跑起来

这套 ST-LINK-V3E + OpenOCD 下，`program … verify reset exit` 之后串口一片安静；
补一条 `reset run` 才真正开始跑。另外对运行中的核发 `halt` 会超时，所以本工程
`HardFault_Handler` 直接把 PC/LR/CFSR 打到串口，不依赖调试器。

```bash
make flash
openocd -f openocd/st_nucleo_h7.cfg \
  -c "reset_config srst_only connect_assert_srst; adapter speed 50; init; reset run; shutdown"
```

## 文件职责

| 文件 | 作用 |
|---|---|
| `Core/Src/app_eth.c` | `heth`、`HAL_ETH_MspInit`（RMII 引脚/AF11/时钟/NVIC 6）、MDIO 扫描、`app_eth_link_up()`、`app_eth_report()` |
| `Core/Src/app_net.c` | 包池 24×1536 → `nx_ip_create`（静态 IP）→ ARP/ICMP/UDP → UDP 回显线程（端口 7）+ 链路监视；`net_dbg_*` 观测变量 |
| `Core/Src/main.c` | `MPU_Config()` + I/D-cache，`app_eth_init()`（在 `tx_kernel_enter()` 之前），monitor 每秒一行状态，`con_raw*` 无锁串口输出 |
| `Core/Src/stm32h7xx_it.c` | `ETH_IRQHandler`；`HardFault_Handler` 打 PC/LR/CFSR 到串口 |
| `Core/Inc/nx_user.h` | `NX_ENABLE_INTERFACE_CAPABILITY` |
| `Core/Inc/nx_stm32_eth_config.h` | `#define eth_handle heth` —— 把 ST 驱动接到本工程的句柄 |
| `Core/Inc/stm32h7xx_hal_conf.h` | `HAL_ETH_MODULE_ENABLED`、`ETH_RX/TX_DESC_CNT = 8`、`TICK_INT_PRIORITY = 0x0C` |
| `Makefile` | `-DNX_INCLUDE_USER_DEFINE_FILE`、NetXDuo 全量 `common/src/*.c` + ST 驱动 + PHY + `lan8742.c`；`TARGET = netxduo_eth` |
| `STM32H753ZITX_FLASH.ld` | 新增 `ASSERT(_ebss <= 0x24010000)`，与 `MPU_Config()` 对齐 |

## 下一步

1. 先固定用直连静态 IP 工作（板 `192.168.1.220/24`，PC 网口 `192.168.1.3/24`）；
   DHCP 客户端以后有需要再接（`addons/dhcp/nxd_dhcp_client.c`，
   `NX_DHCP_CLIENT_RESTORE_STATE`）。
2. `net` 控制台命令集：显示 IP / ARP 表 / 收发包计数、手动重新协商。
3. 真正的用途：把采集窗口从 UDP 流到 PC（每包一个窗口记录，PC 端存 CSV），
   或者用 TCP 走一遍吞吐测量，看 100M-full 下的实际上限。
4. 如果之后必须经 ZTE 路由器工作，再查路由器 LAN 口的 STP/RSTP、EEE/绿色节能、
   端口隔离/端口安全设置，或换路由器。
