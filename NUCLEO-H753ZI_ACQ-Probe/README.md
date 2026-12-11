# NUCLEO-H753ZI 采集通路探针（阶段 1）

USB 数据记录仪移植的**第 1 步**：把 H563ZI 上那套 ADC 采集链在 H7 上重建并验证。

H563ZI 版本用 `ADC1` + **GPDMA1 链表节点** + TrustZone 属性；H7 全都没有：
没有 GPDMA 链表 API、没有 TrustZone、也没有 `GTZC`。H7 的对应做法是
**普通 DMA1 Stream + 循环模式**，采样率靠 TIM3 TRGO 触发。本工程就是把这条链路跑通。

## 链路

```
TIM3 update ──TRGO──► ADC1 扫描 5 个 rank ──DMA1_Stream1──► 双半缓冲（D2 SRAM）
                                                                    │
                                             半满/全满中断把半个缓冲拷进
                                             交织环形缓冲（8 K 样本）
                                                                    │
                                             主循环按帧拆解 → 每通道 min/max/avg
```

| 项目 | 取值 | 依据 |
|---|---|---|
| SYSCLK / AXI / APB1 | 400 / 200 / 100 MHz | 与点灯工程一致 |
| TIM3 时钟 | **200 MHz**（APB1 定时器时钟 = 2 × PCLK1）| RM0433 复位与时钟章节 |
| 触发率 | 10 kHz（PSC=199, ARR=99）| `ACQ_RATE_HZ` |
| ADC 内核时钟 | **36 MHz**（PLL2P，M=4 N=180 P=10）| DS12117 §6.3.20：16-bit BOOST 上限 36 MHz |
| 分辨率 / 采样时间 | 16 bit / 64.5 cycles | |
| 序列 | INP15(PA3/A0)、INP10(PC0/A1)、INP13(PC3/A2)、INP5(PB1/A3)、**INP18(PA4)** | UM2407 Table 20 |
| DMA | DMA1_Stream1，`DMA_REQUEST_ADC1`，periph/mem 半字，循环 | |
| DMA 缓冲 | 2 × 256 帧 × 5 通道 = 2560 半字，放在 **D2 SRAM @0x3000_0000** | 见下 |
| 环形缓冲 | 8192 样本（2 的幂）| |
| 统计窗口 | 512 帧，快照一次 | |

第 5 个 rank 是 `PA4`，它同时是 `DAC1_OUT1`，所以**不用接任何线**就能往 DMA 流里
注入一个已知信号——这是整套验证能定量的关键。

### 为什么 DMA 缓冲要放 D2 SRAM

H7 的 AXI SRAM（0x2400_0000）在 D1 域，DMA1/DMA2 在 D2 域。跨域访问能用，但一旦
打开 D-Cache 就要做 clean/invalidate 维护。把这些缓冲放进 D2 SRAM、并保持 D-Cache
关闭（本工程从未开启），可以完全绕开一致性问题。链接脚本里新增了：

```
RAM_D2 (xrw) : ORIGIN = 0x30000000, LENGTH = 288K
.dma_buffer (NOLOAD) : { *(.dma_buffer) } >RAM_D2
```

`arm-none-eabi-nm` 可见 `acq_dma_buf` 落在 `0x30000000`。

## 实测结果（2026-12-10，本板）

全部由芯片自己计量（DWT 周期计数器 + 中断计数），不依赖主机时间：

| 观测 | 读数 | 判读 |
|---|---|---|
| `acq_status` | **0** | 初始化、校准、序列自检全部通过 |
| `acq_triggers` | 30,711 | TIM3 更新事件数 |
| `acq_isr_samples` | 156,160 | DMA 实际搬运的样本数 |
| 每触发样本数 | 156160 / 30711 = **5.08** | 应为 5，符合配置 |
| `acq_sample_rate` | **50,413 samples/s** | 5 通道 × 10 kHz |
| `acq_frame_rate` | **10,082 frames/s** | 目标 10 kHz，误差 0.8 % |
| `acq_ring_drops` | **0** | 8 K 环形缓冲无溢出 |
| `acq_snap_avg[4]`（PA4） | 32,771 | = 1.623 V，DAC 停在 2048/4095 |
| `acq_dac_sweep` | **400 / 32,760 / 64,906** | DAC 码 0 / 2048 / 4095，线性满量程 |
| `acq_snap_avg[0..3]` | 24,043 / 18,575 / 14,085 / 9,327 | 四个悬空排针，各自独立变化 |

DAC→ADC 回环跨度 64,906 / 65,535 = **99.0 %**，与纯轮询探针（98.4 %）一致，
说明 DMA 路径没有丢样本、没有错位。

## 踩到的两个坑（都已修，值得记下来）

### 1. `ADC_REGULAR_RANK_x` 不是 1..N，而是编码后的位偏移

```c
/* 错：LL 会把这个值当移位量用 */
cfg.Rank = i + 1U;

/* 对：原样使用常量 */
static const uint32_t ranks[5] = {ADC_REGULAR_RANK_1, ..., ADC_REGULAR_RANK_5};
cfg.Rank = ranks[i];
```

H7 的常量实际值是 `rank1=6`、`rank2=12`、`rank5=0x100`
（`ADC_SQRx_REGOFFSET | 位域偏移`）。传 1..5 会让 `LL_ADC_REG_SetSequencerRanks()`
用错移位量去写 `SQR1`，**结果不是报错，而是把序列写坏**：实测 `SQR1` 变成
`0x0000_024A`（L=10、SQ1=9），ADC 每次触发转换 11 个通道，速率虚高 2.2 倍。

因为这种错误完全静默，本工程在配置后加了一道自检：解码 `SQR1`/`SQR2` 与预期
序列比对，不符则 `acq_status = 13`。

> H563ZI 工程里其实写过同样的注释（`app_acq.c` 第 264 行），移植时漏掉了。

### 2. 统计窗口累加器不能在每帧开头清零

最初把 `win_min/max/sum` 的清零写在 `frame_pos == 0` 分支里，也就是**每 5 个样本
清一次**，而 `win_frames` 继续按帧累加。结果平均值恰好是真值的 1/512，并且
`min == max`（每通道只剩最后 1 个样本）。清零必须每次**窗口**一次。

### 附带教训：`make` 失败被 grep 掩盖

用 `grep -cE ' error '` 过滤构建输出，匹配不到 `main.c:271:13: error:` 这种格式，
于是把失败当成功，继续拿旧的 `.o` 去烧写——排查了两轮才开始怀疑构建本身。
正确做法是看 `make` 的退出码。

## 观测方式

```bash
make            # → build/acq_probe.elf
make flash      # OpenOCD 烧写（本机需要 connect_assert_srst + 50 kHz）
arm-none-eabi-nm -n build/acq_probe.elf | grep ' acq_'

openocd -f openocd/st_nucleo_h7.cfg \
  -c "reset_config srst_only connect_assert_srst; adapter speed 50; init; reset run; sleep 3000; halt" \
  -c "echo [format 'status=%d sample_rate=%d frame_rate=%d' [mrw 0x24004180] [mrw 0x240041f8] [mrw 0x240041fc]]" \
  -c "resume; exit"
```

`acq_snap_*` 是 16 位数组，`mrw` 读 32 位字，取低半字时要用 `& 0xffff`。

## 和 H563ZI 工程的对应关系

| H563ZI (`app_acq.c`) | 本工程 | 说明 |
|---|---|---|
| `GPDMA1_Channel1` + `DMA_NodeTypeDef` 链表 + 循环 | `DMA1_Stream1` + `DMA_CIRCULAR` | H7 无 GPDMA 链表 API |
| `HAL_DMAEx_List_*` | `HAL_DMA_Init` / `__HAL_LINKDMA` | |
| `GPDMA1_Channel1_IRQHandler` | `DMA1_Stream1_IRQHandler` | |
| TrustZone 安全属性（`SRCSec/DestSec`）| 不存在 | H7 无 TrustZone |
| `ADC12_COMMON`、H5 的 ADC 实例 | `ADC1` + `ADC3`（内部通道在 ADC3）| H7 内部通道只在 ADC3 |
| 采样率 250 kHz 上限、24.5 cycles | 36 MHz 内核时钟、64.5 cycles | |
| 环形缓冲 8 K、窗口统计、CSV 落盘 | 前两项已实现，CSV 待阶段 3 | |

## 下一步

阶段 2：ThreadX 内核（cortex_m7 port）+ 若干线程 + USART3 控制台，
把本工程的采集循环搬进 `sampler` 线程。
