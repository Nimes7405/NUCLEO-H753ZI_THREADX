# NUCLEO-H753ZI ADC 完整性探针

回答一个问题：**NUCLEO-H563ZI 上那个「外部模拟通道全部锁死」的故障，在 H753ZI 上是否存在？**

答：**不存在。外部通道通路正常。**

## 为什么需要这个探针

H563ZI 的数据记录仪项目被硬件卡死：`VREFINT`、内部温度传感器读数正确，
但**所有外部通道**（PC0/PC1/PC2/PC3、PA4、PA6、PB1 共 7 个引脚、跨 PA/PB/PC 三个端口）
一律读到同一个约 1.2 V 的电平，无论引脚接 GND 还是 3V3。三条独立证据链
（官方例程、DAC→ADC 同焊盘回环、20 通道全扫）都指向「焊盘 → ADC 模拟多路开关」这一段损坏。

把项目迁到 H753ZI 之前，必须先确认新板子的这条通路是好的。本探针就是这个前置验证。

## 自包含测试：不需要接任何线

`PA4` 在 DS12117 引脚表里同时是 **DAC1_OUT1** 和 **ADC12_INP18**：

```
DAC1_OUT1 ──► PA4 焊盘 ──► ADC1_INP18
```

ADC 若读不到自己 DAC 驱动的同一个焊盘，说明「焊盘 → ADC」这段坏了，接什么信号都没用。
这正好复现 H563ZI 的故障判据，而且完全不需要外部信号源或飞线。

## 实现要点

| 项目 | 取值 | 依据 |
|---|---|---|
| SYSCLK / AXI / APB | 400 / 200 / 100 MHz | 与 LED 工程一致 |
| ADC 内核时钟 | **36 MHz**（PLL2P，M=4 N=180 P=10）| DS12117 §6.3.20：16-bit BOOST 模式 fADC 上限 36 MHz |
| 分辨率 | 16 bit | 满量程 65535 |
| 采样时间 | 810.5 cycles | 高阻信号源也够用 |
| 转换方式 | 软件触发 + 轮询 | **刻意不用 DMA**：这一版要单独判定 ADC，DMA 出问题不能混进来 |
| 通道 | A0=PA3/INP15、A1=PC0/INP10、A2=PC3/INP13、A3=PB1/INP5、PA4/INP18 | UM2407 Table 20（ZIO CN9）|
| 内部通道 | VREFINT、温度传感器 → **ADC3** | H7 的 `LL_ADC_CHANNEL_VREFINT` 注释：仅 ADC3 可用 |
| BOOST | HAL 自动（`ADC_ConfigureBoostMode`）| 由 RCC 频率推算，无需手写 |

引脚编号有个坑：UM2407 的 Arduino 模拟口是 **A0=PA3、A1=PC0、A2=PC3、A3=PB1**，
和 H563ZI（A1=PC0、A2=PC3、A4=PC2、A5=PF11）不是一套映射，移植时不能照抄。

## 观测方式（无需串口）

结果放在 `probe_*` 变量里，用 OpenOCD 通过 SWD 读：

```bash
arm-none-eabi-nm -n build/adc_probe.elf | grep ' probe_'

openocd -f openocd/st_nucleo_h7.cfg \
  -c "reset_config srst_only connect_assert_srst; adapter speed 50; init; reset run; sleep 900; halt" \
  -c "echo [format 'passes=%d errors=%d span=%d vdda_mv=%d' [mrw 0x24000108] [mrw 0x2400010c] [mrw 0x24000110] [mrw 0x24000134]]" \
  -c "echo [format 'pa4=%d vrefint=%d ts=%d' [expr {[mrw 0x2400011c] & 0xffff}] [expr {[mrw 0x2400011e] & 0xffff}] [expr {[mrw 0x24000120] & 0xffff}]]" \
  -c "resume; exit"
```

`probe_*` 是 16 位变量，`mrw` 读的是 32 位字，所以要用 `& 0xffff` 取低半字。

## 实测结果（2026-12-10，本板）

| 观测 | 读数 | 判读 |
|---|---|---|
| `passes` | 48（持续增长）| 采样循环正常运行 |
| `errors` | **0** | 所有 HAL 调用成功，无超时 |
| `probe_vrefint` | 24431 / 65535 | 37.3 % × VDDA → **1.21 V，正确** |
| `probe_vdda_mv` | **3245 mV** | 由 VREFINT 反推，符合 3.3 V 供电 |
| `probe_ts` | 12358 → 0.612 V | 约 22 °C，合理 |
| **`probe_pa4`** | **32939** | DAC=2048 时理论 1.623 V，实测 **1.631 V**，误差 8 mV |
| `probe_sweep` | 412 → 9347 → 18640 → 28020 → 37396 → 46824 → 56110 → **64921** | DAC 码 0→4095，ADC 单调跟随 |
| `probe_loopback_span` | **64509**（满量程 65535，98.4 %）| 外部模拟通路全程可用 |
| `probe_a0..a3` | 9920 / 2829 / 5578 / 5824（悬空、逐次变化）| 各通道互相独立，**不是** H563ZI 那种全部锁在同一电平 |

**结论**：外部通道（经 PA4 焊盘验证）能正确跟随 0–VDDA 的输入，内部基准与温度也正常。
H563ZI 的 ADC 故障在 H753ZI 上**不复现**，可以把数据记录仪项目迁过来。

## 决定性复验（2026-12-11，真实外部电压）

上面的回环证据有一个方法论缺口，和 H563ZI 那次承认过的是同一个：**PA4 上 DAC 和 ADC
共用同一个片内节点**，如果焊盘或键合线断了，回环照样漂亮，而且这个测试只覆盖一个通道。
H563ZI 的故障恰好断在采样网络内部，所以回环抓到了——那是运气，不是保证。

所以按 H563ZI 定案时的同一标准重做一次：**一根杜邦线把 PA4（DAC1_OUT1，Zio 第 17 位）
接到 A1（PC0 / ADC1_INP10）**，用 DAC 给电压、在**另一个通道**上通过**真实外部导线**读回。
用 `dac <code>` + `level`（`level` 在 logger 工程里，用 ADC2 轮询读 8 次取平均，不干扰
ADC1 的 DMA 环）。DAC 与 ADC 用同一个 VDDA 基准，所以直接比**码值**即可，不引入基准误差：
12 位的 DAC 码在 16 位 ADC 上应放大 16 倍。

| DAC 码 | 期望码（×16） | A1 / PC0 实测 | 误差 | PA4 / INP18 实测 |
| --- | --- | --- | --- | --- |
| 0 | 0 | 439 | +0.67 % | 344 |
| 512 | 8192 | 8218 | **+0.04 %** | 8123 |
| 2048 | 32768 | 32830 | **+0.09 %** | 32759 |
| 3584 | 57344 | 57276 | **−0.10 %** | 57364 |
| 4095 | 65520 | 64866 | −1.00 % | 64872 |

- 中间三点（0.41 / 1.65 / 2.88 V）误差都在 **±0.1 %** 以内，相邻两点间增益
  **15.97–16.02 码/码**（理想 16.00）。
- 两端各约 100 mV 的偏差是**输出摆幅限制**，不是通路故障：DAC 输出缓冲到不了真正的
  0 V（实测 17–22 mV），满量程端 ADC 也在饱和区。
- PA4（片内节点）与 A1（外部导线）在每一点上互相吻合在 **±90 码（≈4.5 mV）**以内，
  说明焊盘本身和采样网络是一致的——这正是回环测不到的那一段。

**结论（按 H563ZI 的同一标准）：外部模拟输入通路正常。** H563ZI 那台是"接 3.3 V、
接 0 V、悬空三者读数相同（1493 / 1497 / 1481）"，本板是"逐点跟随、三点线性、误差
0.1 %"，两种签名完全不同。

## 构建与烧写

```bash
make            # → build/adc_probe.elf + .bin
make flash      # OpenOCD 烧写（本机 ST-LINK 需 connect_assert_srst + 50 kHz）
make symbols    # 确认 HAL_MspInit 是 'T' 不是 'W'
```

`make flash` 里的 `reset_config srst_only connect_assert_srst; adapter speed 50`
是本机 ST-LINK-V3E 的必需项：默认 1800 kHz 直接连接会 `target examination failed`。
