# Application Note — NUCLEO-H753ZI 开发规划

> 面向对象：准备把当前 NUCLEO-H753ZI 工程集合当作后续产品原型底座继续开发的人。
> 参考 STM32CubeH7 包里的 `Projects/` 例程，沿用 H563ZI 那套“先盘点基线 → 找缺口 →
> 选方向 → 分阶段验收”的方式。当前先以**板子直连 PC、静态 IP** 作为工作方式。

---

## 1. 现有基线（已实测）

| 工程 | 已证明的能力 | 关键实测 |
| --- | --- | --- |
| [`NUCLEO-H753ZI_LED-Blink`](./NUCLEO-H753ZI_LED-Blink/README.md) | 400 MHz 时钟、GPIO/EXTI、WFI | 按键 PC13 翻转 LD1，无 CubeMX/CubeIDE |
| [`NUCLEO-H753ZI_ADC-Probe`](./NUCLEO-H753ZI_ADC-Probe/README.md) | 模拟链路与 DAC/ADC 回环 | DAC1_OUT1→ADC1_INP18，64509/65535 codes（98.4%） |
| [`NUCLEO-H753ZI_ACQ-Probe`](./NUCLEO-H753ZI_ACQ-Probe/README.md) | TIM3 TRGO→ADC1 多通道→DMA 循环 | 50495 samples/s、10082 frames/s，10 kHz 目标误差 0.8%，零丢弃 |
| [`NUCLEO-H753ZI_CRYP-Probe`](./NUCLEO-H753ZI_CRYP-Probe/README.md) | 路线 2 P2 前置：CRYP(AES)/HASH(SHA-256/SHA-1/HMAC)/RNG 的 KAT、HAL 字节序契约与吞吐 | 13/13 KAT；真实字节流需 `CRYP_BYTE_SWAP`+字节宽度单位（key/ICB 仍为大端字）；AES-GCM 86.6 Mbit/s、AES-CTR 91.0 Mbit/s、SHA-256 431 Mbit/s、RNG 约 1.9–2.0 M words/s（HSI48，无 seed/clock 错误） |
| [`NUCLEO-H753ZI_THREADX_Tx-TlsNode`](./NUCLEO-H753ZI_THREADX_Tx-TlsNode/README.md) | 路线 2 P2：NetXDuo + mbedTLS 2.16.2（ST CRYP/HASH alt + RNG 熵源，D2 静态堆 128 KB + 线程栈）+ TLS 1.2 服务器（TCP 8443，自签 ECDSA P-256 证书，`mbedtls_ssl_set_bio` 接 NetXDuo socket，行协议 `ping/stat/echo/stream/uplink/quit`）+ DTLS 1.2 服务器（UDP 8444，datagram bio + timer 回调）+ `tools/tls_client.py` | mbedTLS 13/13 模块自检 PASS；100/100 次 TLS 握手（mean 292 ms）；TLS 载荷 AES-GCM 28.1–28.6 Mbit/s（板→PC）/ 24.5–25.0 Mbit/s（PC→板）；DTLS 10/10 会话（握手 286–295 ms）；mbedTLS 堆峰值 87.6 KB/128 KB；一次一个加密会话（TX_MUTEX 串行） |
| [`NUCLEO-H753ZI_THREADX_Tx-Bringup`](./NUCLEO-H753ZI_THREADX_Tx-Bringup/README.md) | ThreadX 6.4、HAL tick 移到 TIM6、静态线程/USART3 控制台 | 三线程 + 心跳 + 控制台 |
| [`NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog`](./NUCLEO-H753ZI_THREADX_Tx-Acq-FileLog/README.md) | 采集窗口→FileX+LevelX（RAM 盘/SPI microSD）、RTC、IWDG、USBX CDC-ACM + 只读 MSC、卡所有权切换 | 4 通道 10 kHz、500 帧窗口、CSV 轮转、长跑 `drops=0` |
| [`NUCLEO-H753ZI_THREADX_Tx-NetXDuo`](./NUCLEO-H753ZI_THREADX_Tx-NetXDuo/README.md) | RMII + LAN8742A、NetXDuo 6.1 + ST MAC 驱动、静态 IP、ARP/ICMP/UDP 回显；D-cache/MPU 与复位收包窗口已定位 | `ping` 5/5、UDP 端口 7 回显；直连复位后约 2.0 s 开始收包 |
| [`NUCLEO-H753ZI_THREADX_Tx-NetTools`](./NUCLEO-H753ZI_THREADX_Tx-NetTools/README.md) | 路线 1 P1：NetXDuo + USART3 `net` 控制台、`net status`（IP/链路跳变计数/IP·UDP·ICMP·ARP/包池空闲/线程栈水位）、板端 `net ping`、链路事件通知 IP 线程 | 复位后 1.5 s 链路 up；`net ping` 610 µs；拔插网线 6 次均恢复（经路由器需等 15 s 窗口）；`ping` 5/5、UDP 3/3 |
| [`NUCLEO-H753ZI_THREADX_Tx-Telemetry`](./NUCLEO-H753ZI_THREADX_Tx-Telemetry/README.md) | 路线 1 P2：采集链 + NetXDuo；4 通道 10 kHz → 500 帧原始样本窗口（D2 环零拷贝）→ UDP TEL1（序号/窗口/chunk/CRC32，170+170+160 帧/窗）→ PC `tools/telemetry_rx.py` | 5 分钟 soak 0/18094 报文丢失、0 CRC/乱序/重复、82.6 kB/s、20.1 窗/s；拔插网线 3 次按序号报 4 个缺口并恢复；板端 0 丢样、0 丢窗 |
| [`NUCLEO-H753ZI_THREADX_Tx-StoreForward`](./NUCLEO-H753ZI_THREADX_Tx-StoreForward/README.md) | 路线 1 P3：Tx-Telemetry + FileX/SPI microSD + Flash 参数 NVM（Bank2 sector6/7 追加记录+CRC+双扇区轮换）+ RTC Unix 时间戳填 TEL1 `epoch` + 断链缓存（4 KiB `SFBnnnnn.BIN` 记录，4 MB 轮转，链路恢复后按序回放，live 窗口续写队尾） | 5 s 断链与 ~60 s 断链均 0 丢包/0 缺口回放（后者 2145 窗/6435 报文、4 MB 文件轮转、PC 0 loss/0 gap）；NVM `telem dest`/flags 跨复位保留、`nvm reset` 擦双扇区；live 38 s 605 窗 0 丢包且 TEL1 epoch 为 RTC Unix 秒 |
| [`NUCLEO-H753ZI_THREADX_Tx-TelemetryRel`](./NUCLEO-H753ZI_THREADX_Tx-TelemetryRel/README.md) | 路线 1 P4：`-O2` 基线 + `ver`（git hash/UTC/opt）、NetXDuo TCP 5006 吞吐（sink/source，`tools/tcp_bench.py`）、带 ping 门限的 NVM 自动启动、IWDG（4 s/9 线程心跳/栈 canary）、复位原因+故障记录（RTC 备份寄存器 + SD `FAULT.LOG`）、`tools/soak.py` / `tools/link_flap_test.py` | `-O2` text 156 KB（同源 `-O0` 241 KB）；TCP 32 MiB×2 双向 94.5–94.8 Mbit/s、0 数据错误；10 min soak 12 085 窗/36 255 报文 0 loss/0 gap/20.09 win/s；5 次 PHY 掉电回放 0 loss/0 gap（1561/1561 窗完整）；`wdg stall telem` 1.5 s 判定、~5 s IWDG 复位并留下 `kind=watchdog`；`fault test` 注入 UsageFault 后 `kind=hardfault` 记录跨复位保留、`fault clear` 清空且复位后仍为 `none`；双 Bank 布局（768 KB 镜像槽 + 两 Bank 的 6/7 NVM、4 扇区扫描、只写逻辑 Bank 2）与 `swap` 往返：换页前后 NVM 参数保留、`nvm reset` tombstone 生效 |

当前资源：Flash 2048 KB（双 Bank），AXI SRAM 512 KB，D2 SRAM 288 KB。三个较大工程的
`-O0` 占用：NetXDuo `text 86.8 KB / bss 62.5 KB`，Acq-FileLog `text 206 KB / bss 198 KB`，
StoreForward `text 204 KB / bss 184 KB`，余量充足；量产前应切到 `-O2/-Os` 重新做一次基线。

**已确认的硬件/平台约束**

- Ethernet：LAN8742A + RMII，PHY 提供 50 MHz `RMII_REF_CLK`；DMA 描述符/包池必须留在
  AXI SRAM 前 128 KB non-cacheable 区域（`MPU_Config()` 的 128 KB 区域 + 链接脚本断言；
  `Tx-NetXDuo` 的断言写的是 `0x24010000`（只有 64 KB），`Tx-NetTools` 已改成真正的
  128 KB 边界 `0x24020000`）。
- 存储：当前实际落盘走 SPI microSD（FileX 挂现有 FAT32 分区，不格式化）；USB OTG_FS 只有
  EP0..EP3，CDC+MSC 复合设备已经用满端点方向。
- 安全外设：H753 有 `CRYP`、`HASH`、`RNG`（软件包里有 HAL 驱动与 mbedTLS），没有
  H563 的 TrustZone/GTZC 双世界隔离；安全方案走 CRYP/HASH/RNG + 双 Bank/IAP + RDP。
- 网络：经 ZTE 路由器 LAN 口时复位后有 3–13 s 收包窗口，直连 PC 时消失；链路重新 up
  之后同样有这一段窗口（`Tx-NetTools` 拔插网线实测）。当前的测试策略是复位/链路恢复后
  等 15 s 再发流量。板子 `192.168.1.220/24`，PC `192.168.1.3/24`。

---

## 2. STM32CubeH7/Projects 可借用的部分

`/mnt/study/mcu_fw/STM32CubeH7/Projects/NUCLEO-H753ZI/readme.txt` 明确写着：
**`Projects/NUCLEO-H743ZI` 下的所有工程都兼容 NUCLEO-H753ZI**；H753 的 crypto 参考在
`Projects/STM32H743I-EVAL/Examples/CRYP`。

### 2.1 建议直接参考/移植的例程

| CubeH7 路径 | 可借什么 | 用在哪 | 优先级 |
| --- | --- | --- | --- |
| `NUCLEO-H743ZI/Examples/FLASH/FLASH_EraseProgram`、`FLASH_SwapBank` | 内部 Flash 擦写、双 Bank 切换 | 参数/NVM、A/B 升级 | 高 |
| `NUCLEO-H743ZI/Applications/EEPROM/EEPROM_Emulation` | EEPROM 模拟（磨损/掉电安全思路） | 设备参数、阈值、网络配置保存 | 高 |
| `STM32H743I-EVAL/Applications/IAP/IAP_Main`、`IAP_Binary_Template` | 跳转应用、镜像头、双区升级骨架 | 远程/本地固件升级 | 中高 |
| `NUCLEO-H743ZI/Examples/RNG/RNG_MultiRNG` | RNG 自检与取数 | TLS/密钥/随机种子 | 高 |
| `STM32H743I-EVAL/Examples/CRYP/CRYP_AESGCM`、`CRYP_AESCCM_IT`、`CRYP_AESModes` | CRYP AES-GCM/CCM/多模式与 DMA | 链路加密、mbedTLS 硬件加速 | 高 |
| `STM32H743I-EVAL/Examples/HASH/HASH_SHA224SHA256_DMA`、`HASH_HMAC_SHA1MD5` | HASH/HMAC 硬件计算 | 固件摘要、消息认证 | 中高 |
| `STM32H743I-EVAL/Applications/mbedTLS/{Crypto_Selftest,SSL_Server,SSL_Client}` | mbedTLS 配置、证书/握手流程、RNG 接入 | TLS/DTLS 服务 | 中 |
| `NUCLEO-H743ZI/Applications/LwIP/LwIP_HTTP_Server_Netconn_RTOS`；`STM32H743I-EVAL/Applications/LwIP/{LwIP_UDP/TCP_Echo_Server,LwIP_TFTP_Server}` | HTTP/TCP/UDP/TFTP 服务形态与线程组织 | 协议参考；**网络栈继续用已验证的 NetXDuo，不换 LwIP** | 中 |
| `NUCLEO-H743ZI/Applications/FatFS/FatFS_uSD_Standalone`；`STM32H743I-EVAL/Applications/FatFs/FatFs_USBDisk_RTOS` | 文件系统 + USB 盘共享介质 | 与现有 FileX/MSC 对照参考 | 低中 |
| `NUCLEO-H743ZI/Applications/FreeRTOS/FreeRTOS_MPU` | MPU 多区域配置思路 | 线程隔离/栈保护 | 低中 |
| `NUCLEO-H743ZI/Examples/{ADC,DAC,DMA,TIM,SPI,I2C,UART/USART,RTC,IWDG,WWDG,PWR,GPIO}` | 外设配置/回归参考 | 现有工程已验证的多数外设可作对照 | 低（按需） |
| `STM32H743I-EVAL/Applications/USB_Device/{CDC,MSC,DFU,HID}` | USB 设备类实现参考 | 现有 CDC+MSC 已跑通；DFU 可参考做升级 | 低中 |

以下与本板目标关系不大，暂不排期：`Demonstrations`、Display/LTDC/QSPI/FMC/SD/JPEG/SAI/
DFSDM/DMA2D/MDMA/HRTIM，以及需要外接收发器的 `FDCAN` 等。

### 2.2 中间件清单

- **已有并能直接用**：ThreadX 6.4、NetXDuo 6.1（H5 包），NetXDuo addons 包含
  `dhcp`、`auto_ip`、`dns`、`http`、`mqtt`、`telnet`、`tftp`、`sntp`、`web`、`cloud`、`BSD` 等；
  CubeH7 包里有完整 `Middlewares/Third_Party/mbedTLS`。
- **需要新接入的**：`CRYP`/`HASH`/`RNG` 的 HAL 使能与自检；mbedTLS 与 NetXDuo 的 socket/网络适配
  （ST 的现成例程基于 LwIP/FreeRTOS，可借配置与握手流程，但要自己接到 NetXDuo 线程模型）；
  内部 Flash EEPROM 模拟/双 Bank IAP 的 H753 适配。

---

## 3. 从“能跑”到“能用”还差什么

| # | 缺口 | 说明 |
| --- | --- | --- |
| 1 | **采集和网络还没合体** | 目前 ACQ/FileLog 与 NetXDuo 是两个独立工程；下一步应把“窗口记录”直接通过 UDP/TCP 发到 PC |
| 2 | **网络可观测性** | 需要 `net` 控制台/状态接口：IP、链路、ARP、收发包、丢包、包池空闲、线程栈水位 |
| 3 | **链路异常与重连** | 网线拔插、对端重启、路由器异常要有恢复验证和计数；DHCP/静态回退策略待定 |
| 4 | **参数与配置持久化** | IP/端口/采集参数/RTC 标定需要 Flash NVM（双备份+CRC+追加日志），不能每次重烧 |
| 5 | **存储与网络协同** | SD 写、USB MSC 只读/可写、网络上传三者要明确介质所有权和断链缓存策略 |
| 6 | **安全通信** | 当前只有明文 UDP；需要时用 CRYP/HASH/RNG + mbedTLS 上 TLS/DTLS，并做吞吐/内存预算 |
| 7 | **固件升级** | 需要镜像头、签名/哈希校验、双 Bank 切换与回滚；H753 无 TrustZone，需靠 Bootloader/RDP 约束 |
| 8 | **日志与故障记录** | `printf` 仍非产品级；建议环形日志 + 独立输出线程/分级裁剪，HardFault 记录落盘或备份寄存器 |
| 9 | **构建与性能基线** | 当前 `-O0`；应做 `-O2/-Os`、固件版本+git hash 可查询、TCP 吞吐/采集长跑基线 |

---

## 4. 可选应用方向

### 方向 A：实时采集遥测节点（★★★★★，最适合先做）

- **场景**：4 通道 10 kHz 采集窗口通过以太网流到 PC，PC 存 CSV，后续扩到多板。
- **现有基础**：`ACQ-Probe` 的 TIM3→ADC1→DMA 链、`Acq-FileLog` 的 500 帧窗口/环形缓冲、
  `NetXDuo` 的 RMII + UDP/TCP 已验证。
- **要补什么**：窗口协议（序号/时间戳/通道数/窗口号）、采集线程→网络发送线程的零拷贝/
  环形队列、PC 端接收统计脚本（丢帧、乱序、抖动、校验和）、TCP 吞吐测试。
- **ST 参考**：`NUCLEO-H743ZI/Examples/ADC/*`、`DMA/*`、`TIM/*`；协议服务形态看
  `STM32H743I-EVAL/Applications/LwIP/LwIP_UDP_Echo_Server`、`LwIP_TCP_Echo_Server`（只借形态）。

### 方向 B：本地记录 + 断链续传（★★★★）

- **场景**：网线断开时继续落 SD，恢复后把缺的记录/文件传到 PC；USB 插上时导出文件。
- **现有基础**：FileX/LevelX + SPI microSD、RTC 时间戳、IWDG、USB MSC 所有权切换。
- **要补什么**：SD 写/网络上传并行时的缓冲与背压、断点续传索引、文件轮转/容量策略、
  Flash 参数保存、RTC/SNTP 校时。
- **ST 参考**：`FatFs_uSD_Standalone`、`FatFs_USBDisk_RTOS`、`EEPROM_Emulation`。

### 方向 C：网络控制/服务节点（★★★★）

- **场景**：板端提供 `net` 命令、状态查询、TFTP/HTTP/MQTT 上报或远程配置。
- **现有基础**：NetXDuo 6.1 + H5 包里的 `telnet`/`tftp`/`http`/`mqtt`/`sntp`/`dhcp` addons。
- **要补什么**：统一 CLI/状态协议、线程优先级与栈预算、断链重连、可选 HTTP/TFTP 服务。
- **ST 参考**：`LwIP_HTTP_Server_Netconn_RTOS`、`LwIP_TFTP_Server`（借服务结构，不引入 LwIP）。

### 方向 D：安全通信与 OTA（★★★，按需）

- **场景**：设备身份认证/TLS 通信/签名固件升级。
- **现有基础**：H753 有 CRYP/HASH/RNG；CubeH7 有 mbedTLS 和 CRYP/HASH/RNG 例程；2 MB 双 Bank Flash。
- **要补什么**：mbedTLS 配置与 NetXDuo 适配、密钥存储/轮换、镜像头+签名校验、IAP/双 Bank
  切换回滚、RDP/调试口收紧；先测 TLS 握手耗时和内存占用。
- **ST 参考**：`STM32H743I-EVAL/Examples/CRYP/*`、`Examples/HASH/*`、
  `Applications/mbedTLS/{Crypto_Selftest,SSL_Server,SSL_Client}`、`Applications/IAP/*`。
- **注意**：没有 TrustZone，不要把 H563ZI 的 Secure/NS 双镜像方案直接搬过来；安全边界靠
  Bootloader/只读校验、RDP 和密钥保护来设计。

---

## 5. 推荐路线（先走一条，不要并行铺开）

### 路线 1：实时采集遥测节点（推荐先做）

```
P0 基线（已完成）
 → P1 网络可观测性：net 控制台 + 状态 + 包池/线程统计 + 链路重连复测
 → P2 ACQ + NetXDuo：采集窗口 UDP 流到 PC + PC CSV 统计脚本
 → P3 存储/配置：SD 断链缓存 + 参数 NVM（EEPROM 模拟）+ RTC/SNTP
 → P4 吞吐/可靠性（已完成）：-O2 基线、TCP 吞吐、24 h soak 工具、IWDG/故障记录
```

验收建议：
- 4 通道 10 kHz 窗口持续 1 h 丢包 < 0.1%，PC 能按序号发现并报告缺失；
- 拔插网线/对端重启 100 次自动恢复；
- `net status` 可读出 IP、链路、TX/RX、丢包、包池空闲、线程栈水位；
- 复位/上电后 2–3 s 内开始收包（直连静态 IP）；
- TCP 吞吐有明确数值（100M-full 下实际上限）。

### 路线 2：安全网络服务/OTA 节点（后续可选）

```
P0 基线（已完成）
 → P1 网络可观测性（已完成，同路线 1 P1）
 → P2 CRYP/HASH/RNG 自检（`NUCLEO-H753ZI_CRYP-Probe` 已完成）+ mbedTLS TLS/DTLS 接入 NetXDuo
   （`Tx-TlsNode` 已完成）
 → P3 IAP/双 Bank OTA：镜像头 + 哈希/签名 + 切换 + 回滚
 → P4 量产化：-O2/-Os、RDP、版本查询、故障记录
```

验收建议：TLS 握手成功率 100%（100 次）且记录单次耗时；掉电注入 20 次升级均可恢复；
升级后版本/哈希可查询；安全模式下调试口/写保护符合预期。

### 建议新增的工程目录（按需逐步建，保持单目录独立构建）

1. `NUCLEO-H753ZI_THREADX_Tx-NetTools`：从 NetXDuo 派生，加 `net` 控制台/状态/DHCP 可选；
2. `NUCLEO-H753ZI_THREADX_Tx-Telemetry`：ACQ 采集链 + 网络遥测窗口 + PC 接收脚本；
3. `NUCLEO-H753ZI_THREADX_Tx-StoreForward`：FileX/SD + NetXDuo + NVM/断链缓存；
4. 可选探针：`NUCLEO-H753ZI_CRYP-Probe`（CRYP/HASH/RNG 自检）、`NUCLEO-H753ZI_IAP-Probe`
   （FLASH_SwapBank/EEPROM 模拟最小验证），通过后再进路线 2。

---

## 6. 风险与注意点

- **路由器收包窗口**：当前已验证是 ZTE 路由器 LAN 口侧问题，直连 PC 无窗口；以后若必须
  经路由器，先处理路由器 LAN 口 STP/RSTP、EEE/绿色节能、端口安全设置。P4 实测时
  `eno1` 处于 DHCP（`default via 192.168.1.1`，即经路由器），复位/`net phy up` 后
  约 9–11 s 才能收包；NetworkManager 里已有 `board-direct`（静态 192.168.1.3/24、
  `never-default=yes`）可直接切换做直连复测。自动启动的 ping 门限会等这个窗口过去，
  不会把首批窗口丢在未解析的 ARP 队列里。
- **D-cache/MPU**：任何新工程都要保留 AXI SRAM 前 128 KB non-cacheable 规划；新增大缓冲区
  要检查链接脚本 `_ebss <= 0x24010000`，否则 DMA/缓存一致性会再出问题。
- **SPI microSD 带宽**：当前落盘/导出走 SPI microSD（外部接线，3.3 V），不是高速 SDMMC；
  高采样率下要同时核算采集、写卡、USB 导出和网络上传的带宽。
- **USB 端点**：OTG_FS 只有 EP0..EP3，CDC+MSC 复合设备已占用完方向；再加 USB 接口要先
  重新规划端点/IAD。
- **mbedTLS 资源**：TLS 会显著增加包池/堆/栈占用；先用 `Crypto_Selftest` 测内存和耗时，
  再决定哪些业务走加密。
- **无 TrustZone**：H753 的安全能力集中在 CRYP/HASH/RNG、双 Bank、RDP；不要照搬 H563ZI
  的 Secure/NS 双镜像和 GTZC 流程。
- **构建模式**：当前为调试方便用 `-O0`；进入 P4 前必须切 `-O2/-Os` 并复测时序/吞吐。

---

## 7. 下一步（按投入产出排序）

1. **路线 1 P1 已完成**：`NUCLEO-H753ZI_THREADX_Tx-NetTools`（`net` 控制台 + `net status`
   + 链路事件/重连复测），见它的 README。
2. **路线 1 P2 已完成**：`NUCLEO-H753ZI_THREADX_Tx-Telemetry`（采集链 + UDP TEL1 流到 PC
   + `tools/telemetry_rx.py`），见它的 README。PC 端按序号报缺失/乱序/抖动已验证。
   剩下的验收项（1 h 连续、100 次拔插）留给 P4 的 soak。
3. **路线 1 P3 已完成**：`NUCLEO-H753ZI_THREADX_Tx-StoreForward`（FileX/SD + NetXDuo +
   Flash 参数 NVM + RTC Unix 时间戳 + 断链缓存），见它的 README。
4. **路线 1 P4 已完成**：`NUCLEO-H753ZI_THREADX_Tx-TelemetryRel`（`-O2` 基线、TCP 5006
   吞吐、NVM 自动启动 + ping 门限、IWDG/故障记录、`tools/soak.py` /
   `tools/link_flap_test.py`），见它的 README。实测见上表；24 h 全量 soak 的运行命令：
   `tools/soak.py --duration 86400 --csv ... --report ... --check-every 60 --quiet`。
5. **路线 2 P2 进行中**：CRYP/HASH/RNG 探针 `NUCLEO-H753ZI_CRYP-Probe` 已完成
   （13/13 KAT；真实字节流用 `CRYP_BYTE_SWAP` + 字节宽度单位，key/ICB 仍为大端字；
   AES-GCM 86.6 Mbit/s、AES-CTR 91.0 Mbit/s、SHA-256 431 Mbit/s、RNG 约 1.9–2.0 M words/s，
   HSI48 时钟且无 seed/clock 错误）；`NUCLEO-H753ZI_THREADX_Tx-TlsNode` 把 ST 的
   `aes_alt`/`ccm_alt`/`sha{1,256}_alt`/`md5_alt` 接到 CRYP/HASH、RNG 接
   `MBEDTLS_ENTROPY_HARDWARE_ALT`，在 NetXDuo 上跑起 TLS 1.2 服务器（TCP 8443，
   `tools/tls_client.py`）和 DTLS 1.2 服务器（UDP 8444，openssl s_client 验证）：
   mbedTLS 13/13 自检 PASS、100/100 次 TLS 握手（mean 292 ms）、TLS 载荷 28.1 Mbit/s
   （板→PC）/ 24.5 Mbit/s（PC→板）、DTLS 10/10 会话（握手 286–295 ms）。路线 2 P2 完成；
   可选增强：`GCM_ALT`（把 28 Mbit/s 拉到 ~86 Mbit/s）、并发会话
   （`MBEDTLS_THREADING_ALT`）。
6. **路线 2 P3 前置已完成（双 Bank 布局 + NVM 迁移）**：`Tx-TelemetryRel` 把 Flash 布局
   定为"每个 Bank 扇区 0..5 = 768 KB 镜像槽、扇区 6/7 = 参数 NVM"，NVM 启动时扫两个
   Bank 的 6/7（4 个扇区）取最新、只写逻辑 Bank 2（`0x081C0000`/`0x081E0000`，非执行
   Bank），`nvm reset` 用 seq+1 的 tombstone 压过换页带来的旧记录；新增 `swap
   [status|on|off]`（`SWAP_BANK` 选项字节 + `NVIC_SystemReset()`，另一 Bank 向量表检查
   通过才允许）。实测同上：同一镜像写入两个 Bank 后 `swap on`/`off` 往返，换页前
   `seq=17` 在换页后从 `0x081c0000` 搬到 `0x080c0000` 仍被读到，保存/`nvm reset`/复位
   都按预期（`Tx-TelemetryRel/README.md` 的"双 Bank 布局与 NVM"）；`Tx-TlsNode` 的
   链接脚本加了同一条 `<= 0x080C0000` 断言。**下一步是路线 2 P3**：镜像头
   （magic/version/size/SHA-256/签名）+ 下载通道（可复用 TLS 8443）+ 切换/回滚。

---

## 8. 参考

- 当前基线见根 [README.md](./README.md) 及各工程 README；
- 路网问题与直连结论见
  [`NUCLEO-H753ZI_THREADX_Tx-NetXDuo/README.md`](./NUCLEO-H753ZI_THREADX_Tx-NetXDuo/README.md)；
- STM32CubeH7 例程根目录：`/mnt/study/mcu_fw/STM32CubeH7/Projects`；
  - 兼容说明：`Projects/NUCLEO-H753ZI/readme.txt`
  - 兼容工程：`Projects/NUCLEO-H743ZI/{Examples,Examples_LL,Applications,Demonstrations}`
  - 密码学/mbedTLS/IAP/更多 LwIP 例程：`Projects/STM32H743I-EVAL/{Examples,Applications}`
- 中间件：`/mnt/study/mcu_fw/STM32CubeH7/Middlewares/Third_Party/mbedTLS`；
  H5 包 `/mnt/study/mcu_fw/stm32CubeH5/STM32Cube_FW_H5_V1.7.0/Middlewares/ST/netxduo`。
