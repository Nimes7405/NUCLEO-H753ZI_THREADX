# NUCLEO-H753ZI CRYP / HASH / RNG 探针（路线 2 P2 前置）

回答一个问题：**把 mbedTLS（TLS/DTLS）接到 NetXDuo 之前，H753ZI 上的
CRYP（AES）、HASH（SHA-256/SHA-1/HMAC）和 RNG 能不能用、按什么字节序喂、
跑多快？**

答：三个 IP 都可用，全部 KAT 通过；CRYP 的字节流输入必须用
`CRYP_BYTE_SWAP` + 字节宽度单位（`DataType=CRYP_BYTE_SWAP`、
`DataWidthUnit=HeaderWidthUnit=CRYP_DATAWIDTHUNIT_BYTE`、`Size`/`HeaderSize`
按字节给），key 和 ICB 仍然保持 ST 例程里的大端 32 位字约定。AES-GCM
轮询模式实测 **86.6 Mbit/s**（4 KiB×8，加/解密一样），SHA-256 **431 Mbit/s**，
RNG **约 1.9–2.0 M words/s**。

## 为什么需要这个探针

路线 2 P2 要在 NetXDuo 上做 TLS/DTLS，mbedTLS 的硬件加速（`aes_alt`/
`sha256_alt` 等）映射到 H7 的 CRYP/HASH 外设。接之前必须先实测三件事，
免得到时把外设问题和协议栈问题混在一起：

1. **KAT**：AES-128/256-GCM、AES-ECB、SHA-256、SHA-1、HMAC-SHA256 的
   标准向量是否逐字节一致；
2. **字节序契约**：TLS 记录里 AAD 是 13 字节（5 字节头 + 8 字节序号），
   不是 4 字节字的整数倍；GCM 的 AAD 长度参与 tag 计算，不能靠补零糊弄。
   ST 的例程全用 `uint32_t` 大端字数组，真实的字节流要怎么喂给 HAL？
3. **速度**：轮询模式下 AES-GCM / SHA-256 / RNG 的吞吐，和现有遥测
   链路（82.6 kB/s = 0.66 Mbit/s）对比留多少余量。

## 实现要点

| 项目 | 取值 | 依据 |
|---|---|---|
| SYSCLK / HCLK / APB | 400 / 200 / 100 MHz | 与 P4 基线相同（HSE bypass 8 MHz，PLL1 M=4 N=400 P=2） |
| CRYP 时钟 | **HCLK = 200 MHz**（D2 AHB2，无内核时钟选择） | RM0433 RCC：`__HAL_RCC_CRYP_CLK_ENABLE()` |
| HASH 时钟 | HCLK | `__HAL_RCC_HASH_CLK_ENABLE()` |
| RNG 内核时钟 | **HSI48**（48 MHz） | 复位默认 `RNGSEL=00(HSI48)`，但 HSI48 复位后是关的，必须先 `__HAL_RCC_HSI48_ENABLE()` 等 `HSI48RDY` 再 `HAL_RCCEx_PeriphCLKConfig(RCC_PERIPHCLK_RNG=HSI48)` |
| 控制台 | USART3 PD8/PD9，115200 | 与 ThreadX 工程一致，`tools/console.py` 直接能看 |
| 观测 | 串口报告 + `cryp_*` 变量 | 任意键重印报告，`r` 重跑全部用例 |
| 构建 | `-O2`（`make OPT=-O0` 可对照） | text 32 792 / data 712 / bss 37 608 |
| D-Cache | 关闭 | 与其它探针一致；CRYP/HASH 轮询模式是 CPU 读写 FIFO 寄存器，不走 DMA，不涉及缓存维护 |

HAL 只开 `CRYP/HASH/RNG/UART`（+ `DMA`：CRYP/HASH 头文件里引用了
`DMA_HandleTypeDef`）。`HASH_HandleTypeDef` 没有 `Instance` 字段（H7 只有
一个 HASH 实例，直接写全局 `HASH`），所以 MSP 里也不能按 `Instance` 判断。

## 测试用例（13 项，全部必须 PASS）

| # | 用例 | 向量 / 判据 | 来源 |
|---:|---|---|---|
| 1 | `aes128-ecb KAT` | key `000102..0f`、pt `00112233..ff` → ct `69c4e0d8..c55a`，再解密回 pt | FIPS-197 |
| 2 | `aes128-gcm KAT (word)` | 60 B 载荷 / 20 B AAD / 12 B IV，ICB=`IV\|\|0x00000002`，enc+tag+dec+tag 四项 | NIST SP 800-38D（ST 例程同款） |
| 3 | `aes256-gcm KAT (word)` | 同上，key 为 256 位重复 | NIST SP 800-38D |
| 4 | `gcm tls-shape 13B AAD` | key `000102..0f`、IV `a0..ab`、AAD 13 B `17 03 03 00 3c 00*7 01`、载荷 `00..3b`，比较密文 + tag；分别尝试 `NO_SWAP` 与 `BYTE_SWAP` | 本工程用 Python `cryptography` AESGCM 生成 |
| 5 | `aes128-gcm 4 KiB x8 enc` | 4 KiB×8 加密+tag，校验首块 `aa873ab8..` 和 tag `0b40abcd..` | 同上 |
| 6 | `aes128-gcm 4 KiB x8 dec` | 解回明文 + tag 与加密一致 | 同上 |
| 7 | `aes128-ctr 4 KiB x8 enc` | 同载荷，ICB=`a0..ab\|\|0x00000000`，校验首块 `077d6340..`（AES 核速率参照） | Python `cryptography` CTR |
| 8 | `sha256("abc") KAT` | `ba7816bf..0015ad` | FIPS-180-4 |
| 9 | `sha256("") KAT` | `e3b0c442..b855` | FIPS-180-4 |
| 10 | `sha1("abc") KAT` | `a9993e36..d89d` | FIPS-180-4 |
| 11 | `hmac-sha256 RFC4231 #1` | key=20×`0x0b`、msg=`Hi There`，key 放 `Init.pKey/KeySize` | RFC 4231 |
| 12 | `sha256 16 KiB` | 载荷 `byte[i]=i&0xff`，校验摘要 `a1f259d4..6654` + 计时 | 同上 |
| 13 | `rng 1024 words` | 1024 个 32 位随机数：DRDY=1、SEIS/CEIS=0、相邻重复=0、32 位里 1 的占比 ≈ 50% | 自检 |

## 实测结果（2026-12-29，本板）

```
CRYP probe git=6c08232-dirty opt=-O2 core=400000000 hclk=200000000 rngsel=0 runs=1
[ 1] aes128-ecb KAT               PASS cyc=4701      enc=1 dec=1
[ 2] aes128-gcm KAT (word)        PASS cyc=16501     enc=1 tag=1 dec=1 dtag=1
[ 3] aes256-gcm KAT (word)        PASS cyc=16583     enc=1 tag=1 dec=1 dtag=1
[ 4] gcm tls-shape 13B AAD        PASS NO_SWAP=0/0 BYTE_SWAP=1/1
[ 5] aes128-gcm 4 KiB x8 enc      PASS cyc=1210598   86.6 Mbit/s  ref=1
[ 6] aes128-gcm 4 KiB x8 dec      PASS cyc=1210338   86.6 Mbit/s  roundtrip=1
[ 7] aes128-ctr 4 KiB x8 enc      PASS cyc=1151960   91.0 Mbit/s  ref=1
[ 8] sha256("abc") KAT            PASS
[ 9] sha256("") KAT               PASS
[10] sha1("abc") KAT              PASS
[11] hmac-sha256 RFC4231 #1       PASS
[12] sha256 16 KiB                PASS cyc=121634    431.0 Mbit/s
[13] rng 1024 words               PASS cyc=211025    62.1 Mbit/s  words/s=1941002 ones=49.5/1000 dup=0 sr=0x1
---- pass=13 fail=0 status=ALL PASS ----
```

报告头的 `git=6c08232-dirty` 是首次实测时的状态（探针文件尚未提交，基线 6c08232）；
提交后重烧会显示提交号本身。`r` 重跑数值可复现（GCM 86.6、CTR 91.0、SHA-256 431.0–431.5 Mbit/s、
RNG 1.94–2.01 M words/s）。

| 观测 | 读数 | 判读 |
|---|---|---|
| KAT | 13/13 PASS | CRYP/HASH/RNG 三条路都通，`-O2` 下可重复（`r` 重跑数值稳定） |
| `gcm tls-shape` | `NO_SWAP=0/0`，`BYTE_SWAP=1/1` | 见下面“字节序契约” |
| AES-GCM 4 KiB | **86.6 Mbit/s**（10.8 MB/s）加密、解密相同 | 轮询模式；相对 0.66 Mbit/s 遥测流约 130 倍余量 |
| AES-CTR 4 KiB | **91.0 Mbit/s** | 与 GCM 差 5%，GHASH 几乎免费，瓶颈是 AES 核 + HAL 轮询循环（约 37 CPU 周期/字节） |
| SHA-256 16 KiB | **431.0 Mbit/s**（53.9 MB/s） | HASH 轮询模式，约 7.4 CPU 周期/字节 |
| RNG | **1.94–2.01 M words/s**、`sr=0x1`、ones=49.5–50.0/1000、dup=0 | HSI48 下每字约 200 CPU 周期；`sr=0x1` 只有 DRDY，无 seed/clock 错误 |

## 结论一：CRYP 的字节序契约（mbedTLS alt 要照这个写）

1. **字模式（ST 例程）**：缓冲区是大端 32 位字数组，`DataType=CRYP_NO_SWAP`、
   `DataWidthUnit=HeaderWidthUnit=WORD`、`Size`/`HeaderSize` 按“字”给。
   key/ICB 也是同一约定。
2. **真实字节流（TLS 记录）**：直接把 `uint8_t *` 强转成 `uint32_t *` 传进去，
   `DataType=CRYP_BYTE_SWAP`、`DataWidthUnit=HeaderWidthUnit=BYTE`、
   `Size`/`HeaderSize` **按字节给**（13 字节 AAD 就是 `HeaderSize=13`），
   密文和 tag 都对得上；同一份缓冲用 `NO_SWAP` 则两项都错（每 4 字节整体
   反序，`NO_SWAP=0/0`）。
3. `key` 和 GCM 的 `pInitVect` **不受 `DataType` 影响**：字节流场景下仍然要按
   大端 32 位字给（IV 12 字节 = 3 个大端字，第 4 个字是计数器 `0x00000002`）。
   这一点 H7 rev.B 及以后的芯片上 HAL 也是这么直接写 `IV0LR..IV1RR` 的。
4. 所以 mbedTLS 的 `aes_alt.c`（以及 GCM 封装）不用手写逐字 `__REV`：
   按字节缓冲 + `CRYP_BYTE_SWAP` 直接走硬件；key/IV 组装成 4 个大端字即可。

## 结论二：RNG 时钟与健康标志

- RNG 在 D2 AHB2；内核时钟复位默认选 HSI48（`RCC_D2CCIP2R.RNGSEL=0`），
  但 **HSI48 复位后默认关闭**，不显式打开 `HAL_RNG_Init()` 会一直等不到
  DRDY。本工程在 `SystemClock_Config()` 里开 HSI48、等 `HSI48RDY`，再
  `HAL_RCCEx_PeriphCLKConfig(RNG=HSI48)`。
- 1024 个字之后 `RNG->SR=0x1`（DRDY=1，SEIS/CEIS=0），没有种子/时钟错误；
  32 位里 1 的占比 50.0/1000，相邻重复 0。
- 顺带一个坑：`HAL_RCCEx_PeriphCLKConfig()` 只在 `PeriphClockSelection` 里
  列了 RNG，不会去动 PLL1，所以在主时钟配置之后调用是安全的。

## 观测方式

```bash
cd NUCLEO-H753ZI_CRYP-Probe
make && make flash
cd .. && PROJ=$PWD/NUCLEO-H753ZI_CRYP-Probe tools/board.sh run
tools/console.py                 # 任意键重印报告，r 重跑全部用例
```

`cryp_*` 汇总变量（`arm-none-eabi-nm -n build/cryp_probe.elf | grep ' cryp_'`
取地址）：`cryp_status`（0=全过）、`cryp_pass_count`、`cryp_fail_count`、
`cryp_gcm_enc_cycles/kbit_s`、`cryp_gcm_dec_cycles/kbit_s`、
`cryp_ctr_cycles/kbit_s`、`cryp_sha256_cycles/kbit_s`、`cryp_rng_cycles/words_s`、
`cryp_gcm_tls_mode`（1=BYTE_SWAP）、`cryp_gcm_noswap_bits`/`cryp_gcm_byteswap_bits`。
这套板子 + ST-LINK 在核心运行时不允许 OpenOCD 读内存，所以日常看串口即可。

## 下一步

`aes_alt`/`sha256_alt`/`mbedtls_gcm` 按上面的字节序契约对接 CRYP/HASH，RNG 接
mbedTLS 的 `MBEDTLS_ENTROPY_HARDWARE_ALT`，再在 NetXDuo 上做 TLS/DTLS
（NetX Secure `nx_secure` 或 mbedTLS 二选一，先看 ST 的
`Applications/mbedTLS/{Crypto_Selftest,SSL_Server,SSL_Client}`）。
