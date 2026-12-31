# Tx-TlsNode：mbedTLS 硬件加速 + TLS/DTLS 1.2 服务（路线 2 P2）

终端操作见 [tools/README.md](../tools/README.md)，TLS 客户端工具是
[`tools/tls_client.py`](../tools/tls_client.py)。

本工程从 [`Tx-NetTools`](../NUCLEO-H753ZI_THREADX_Tx-NetTools/README.md) 派生，在
NetXDuo 6.1 上接入 **mbedTLS 2.16.2**，把 CRYP/HASH/RNG 做成 mbedTLS 的硬件后端，
并用它跑一个 TLS 1.2 服务——[Application_note.md](../Application_note.md) 路线 2 的 P2：

- **ST alt 驱动直接上 CRYP/HASH**：`aes_alt.c` / `ccm_alt.c` / `sha256_alt.c` /
  `sha1_alt.c` / `md5_alt.c` + `cryp_stm32.c` / `hash_stm32.c`，字节流走
  `CRYP_BYTE_SWAP` + 字节宽度单位（契约来自
  [`CRYP-Probe`](../NUCLEO-H753ZI_CRYP-Probe/README.md)）；GCM 没有 alt，mbedTLS 用
  AES-ECB（落在 CRYP 上）自己组；
- **RNG 做熵源**：`hardware_rng.c`（`MBEDTLS_ENTROPY_HARDWARE_ALT`）+ `MBEDTLS_NO_PLATFORM_ENTROPY`，
  时钟 HSI48（在 `SystemClock_Config()` 里显式开，见 CRYP-Probe 的坑）；
- **静态内存**：`MBEDTLS_MEMORY_BUFFER_ALLOC_C` + `MBEDTLS_PLATFORM_MEMORY`，
  96 KB 堆放在 D2 SRAM（`.d2_cpu` 段），libc 堆不参与；`crypto heap` 可看用量；
- **TLS 1.2 服务器**（TCP 8443）：自签 ECDSA P-256 证书（`tls_cert.h`），
  mbedTLS 走 NetXDuo TCP socket 的 `mbedtls_ssl_set_bio()` 回调（自带字节 FIFO），
  握手后是行协议 `ping/stat/echo/stream/uplink/quit`；
- **DTLS 1.2 服务器**（UDP 8444）：同一个证书/key，DATAGRAM transport，无 cookie，
  握手重传交给 mbedTLS（自己的 timer 回调 + UDP 收包超时返回
  `MBEDTLS_ERR_SSL_TIMEOUT`），行协议 `ping/stat/echo/quit`；
- **一次只有一个 mbedTLS 会话**：TLS/DTLS/`crypto selftest` 用同一个 TX_MUTEX 串行
  （mbedTLS 没开 `MBEDTLS_THREADING_C`，静态堆和 CRYP/HASH 寄存器是共享的）；
- **控制台**：`tls` / `dtls`（监听/会话/握手/字节/耗时/错误/对端）、`crypto selftest`
  （13 个 mbedTLS 模块自检 + 各自周期数）、`crypto heap`；monitor 行加了
  `tls=ok/fail dtls=ok/fail`。

## 文件与配置

| 文件 | 作用 |
|---|---|
| `Core/Inc/mbedtls_config.h` | 由 ST `SSL_Server` 例程的配置改来：TLS 1.2（关 TLS1.0/1.1/CBC split）、`MBEDTLS_NET_C` 关、`AES_ALT/CCM_ALT/MD5_ALT/SHA1_ALT/SHA256_ALT`、`ENTROPY_HARDWARE_ALT`、静态堆（`MBEDTLS_MEMORY_BUFFER_ALLOC_C` + `MBEDTLS_PLATFORM_MEMORY` + `MBEDTLS_MEMORY_DEBUG`）、`PLATFORM_PRINTF_ALT` |
| `Core/Src/aes_alt.c` `ccm_alt.c` `md5_alt.c` `sha1_alt.c` `sha256_alt.c` | ST 的 CRYP/HASH alt 实现（`Core/Inc/*_alt.h`、`cryp_stm32.*`、`hash_stm32.*` 原样搬入） |
| `Core/Src/hardware_rng.c` | `mbedtls_hardware_poll()` 走 RNG 外设 |
| `Core/Inc/tls_cert.h` | 自签测试证书 + 私钥（PEM，`CN=stm32h753-tlsnode`，SAN IP:192.168.1.220）；**固件内的测试材料，不是秘密** |
| `Core/Src/app_crypto.c` / `app_crypto.h` | 静态堆初始化、printf 接到 `con_printf`、DWT、13 个 `mbedtls_*_self_test`、会话互斥 |
| `Core/Src/app_tls.c` / `app_tls.h` | TLS 服务线程：TCP 8443 监听、send/recv 回调、握手计时、行协议、计数 |
| `Core/Src/app_dtls.c` / `app_dtls.h` | DTLS 服务线程：UDP 8444 监听、timer 回调、datagram bio、握手计时、行协议、计数 |
| `Core/Src/app_cmd.c` | 新增 `tls`、`dtls`、`crypto [selftest|heap]`；控制台线程栈 4 KB → **12 KB**（见坑 1） |
| `Core/Src/app_net.c` / `app_net.h` | 新增 `nx_tcp_enable()`、`app_net_ip_instance()`、`app_net_tcp_send()`（0 等待的非阻塞发包）、`app_net_udp_send()` |
| `Core/Src/stm32h7xx_hal_msp.c` | 新增 `HAL_RNG_MspInit`（CRYP/HASH 的 MSP 在 ST alt 文件里） |
| `Core/Src/main.c` | HSI48 + `RCC_PERIPHCLK_RNG=HSI48`；`app_crypto_init()`/`app_crypto_thread_init()`；创建 `tls`/`dtls` 线程；monitor 行加 `tls=ok/fail dtls=ok/fail` |
| `STM32H753ZITX_FLASH.ld` | 新增 `.d2_cpu (NOLOAD)` 段（mbedTLS 128 KB 堆 + `tls`/`dtls` 线程栈在 D2 SRAM）；镜像结束 <= `0x080C0000`（双 Bank OTA 的 768 KB 镜像槽，见 `Tx-TelemetryRel/README.md`） |
| `Makefile` | `TARGET=tlsnode`、`OPT ?= -O2`、HAL 加 CRYP/HASH/RNG、`MBEDTLS_SRCS` 全部 `library/*.c`、`-DMBEDTLS_CONFIG_FILE='"mbedtls_config.h"'` |

构建：`text 291 320 / data 448 / bss 279 664`（其中 D2 NOLOAD 占 160 KB；
`_ebss=0x2401c02c`，仍在 128 KB non-cacheable 窗口内）；`crypto_heap` 128 KB
@`0x30000000`、`tls_stack` 16 KB @`0x30020000`、`dtls_stack` 16 KB @`0x30024000`（D2）。
HAL 模块比 NetTools 多 `CRYP/HASH/RNG`；socket/ETH/TCP 之外没有其它外设。

## 行协议（TLS 握手之后，每行一条命令）

| 客户端 | 服务端 |
|---|---|
| `ping\n` | `pong\n` |
| `stat\n` | `stat conn=.. hs_ok=.. hs_fail=.. last_hs_ms=.. rx=.. tx=.. err=..\n` |
| `echo <text>\n` | `<text>\n` |
| `stream <n>\n` | `<n 字节，第 i 字节 = i & 0xFF>`，随后 `done <n> <ms>\n` |
| `uplink <n>\n` | 客户端发 `<n 字节，第 i 字节 = i & 0xFF>`，服务端校验后回 `ok <n> <ms> pattern\n` |
| `quit\n` | `bye\n` → close_notify → TCP 断开 |

`stat` 里的 `rx/tx` 是 TLS 载荷字节（含握手与所有记录），`last_hs_ms` 是板端 DWT 计的
握手时间，客户端 IP 在控制台 `tls` 里显示。DTLS（UDP 8444）用同一套行协议，但不带
`stream`/`uplink`（`ping`/`stat`/`echo`/`quit`）。

```bash
printf 'ping\nquit\n' | openssl s_client -dtls1_2 -connect 192.168.1.220:8444 -quiet         -cipher ECDHE-ECDSA-AES128-GCM-SHA256
```

## 控制台命令（新增部分）

```
tls                  TLS server counters, handshake time, cipher
dtls                 DTLS server counters, handshake time, cipher
crypto [selftest]    run mbedTLS module self-tests (needs an idle crypto session)
crypto heap          mbedTLS static heap current/peak/total
```

`crypto selftest` 在 console 线程里同步跑（约 0.9 s），先拿 1 s 的会话互斥：TLS/DTLS
会话进行中会打印 `crypto: TLS/DTLS session active, retry when idle` 并返回。

## 实测（2026-12-29，本板，`-O2`，经 LAN）

### mbedTLS 自检（`crypto selftest`）

```
crypto: mbedTLS mbed TLS 2.16.2, 13 tests (hardware CRYP/HASH/RNG)
crypto: aes       PASS     402 ms  (160917540 cycles)
crypto: gcm       PASS       4 ms  (1817213 cycles)
crypto: ccm       PASS       0 ms  (28095 cycles)
crypto: sha256    PASS      38 ms  (15280811 cycles)
crypto: sha1      PASS      26 ms  (10755594 cycles)
crypto: md5       PASS       0 ms  (45896 cycles)
crypto: ctr_drbg  PASS       0 ms  (198182 cycles)
crypto: hmac_drbg PASS       1 ms  (559530 cycles)
crypto: entropy   PASS       3 ms  (1555190 cycles)
crypto: base64    PASS       0 ms  (6480 cycles)
crypto: ecp       PASS     304 ms  (121981427 cycles)
crypto: rsa       PASS      93 ms  (37204236 cycles)
crypto: x509      PASS       5 ms  (2203037 cycles)
crypto: pass=13 fail=0  heap cur=37344 peak=44632 total=131072
```

| 观测 | 读数 | 判读 |
|---|---|---|
| 自检 | **13/13 PASS** | CRYP（AES/CCM/GCM）、HASH（SHA-1/SHA-256/MD5）、RNG 熵源在 mbedTLS 里都可用 |
| mbedTLS 堆 | 峰值 44.6 KB（自检）；TLS+DTLS 都建过会话后 `cur=72136 peak=87636 total=131072` | 两个 `ssl_context` 各占 ~33 KB（in/out 缓冲区 16 KB×2），128 KB 静态堆放在 D2 SRAM |
| 线程栈 | `console=4344/12288`、`tls=2688/16384`、`dtls=2772/16384` | 见坑 1、坑 8 |

### TLS 1.2 服务（`tools/tls_client.py`）

```
tls: 192.168.1.220:8443 TLSv1.2 ECDHE-ECDSA-AES256-GCM-SHA384  handshake 295.4 ms
tls: ping -> pong
tls: echo -> hello tlsnode
tls: stat conn=2 hs_ok=2 hs_fail=0 last_hs_ms=294 rx=263764 tx=266186 err=0
tls: stream 1048576 bytes  client 298.2 ms (28.14 Mbit/s)  server: done 1048576 298
tls: uplink 1048576 bytes  client 343.0 ms (24.46 Mbit/s)  server: ok 1048576 344 pattern
```

| 观测 | 读数 | 判读 |
|---|---|---|
| 100 次握手 | **ok=100 fail=0**，min 286.2 / mean 292.4 / max 300.0 ms（客户端）；板端 min 287 / max 301 ms | 验收项：成功率 100% |
| 套件 | `ECDHE-ECDSA-AES256-GCM-SHA384`（客户端默认）、`ECDHE-ECDSA-AES128-GCM-SHA256` 强制（289.5 ms） | 握手耗时在软件 ECDHE/ECDSA（P-256），不在 PRF |
| `stream` 1 MiB | 板→PC **28.1–28.6 Mbit/s**（294–298 ms，与板端 `done ... 298` 一致） | mbedTLS 的 GCM 逐块走 `mbedtls_aes_crypt_ecb`（CRYP alt），比探针里原生 GCM 86.6 Mbit/s 慢约 3×；对 0.66 Mbit/s 遥测流仍有 40× 余量 |
| `uplink` 1 MiB | PC→板 **24.5–25.0 Mbit/s**（336–344 ms），服务端逐字节校验 `i & 0xFF` 全部 `pattern` | 解密方向略慢 |
| 异常连接 | 发 HTTP 明文、accept 后立即断开：`hs_fail=2 err=2`，随后正常握手/数据不受影响 | 握手失败不卡线程，socket 能 relisten |
| 互操作 | `openssl s_client -tls1_2` 与 Python `ssl` 都能握手并收 `pong`/`bye` | 标准实现互通 |

### DTLS 1.2 服务（`openssl s_client -dtls1_2`）

```
pong bye  <- round 1 ... round 10
dtls: listening port=8444 sess=13 active=0 hs_ok=13 hs_fail=0
dtls: hs last=286 ms min=286 max=295  cipher=TLS-ECDHE-ECDSA-WITH-AES-128-GCM-SHA256
```

| 观测 | 读数 | 判读 |
|---|---|---|
| 连续 10 轮 | **10/10**：`ping → pong`、`quit → bye`，`sess=13 hs_ok=13 hs_fail=0` | 握手/重传/close_notify 都正常，没有多余会话 |
| 握手耗时 | 286–295 ms（同 TLS，P-256 软件签名） | 比 TLS 略快（不需要 TCP 三次握手/重传等待） |
| 静默窗口 | `quit` 后 5 s 内同一对端的尾包（close_notify/重传）被丢弃，不另起会话 | 见坑 9 |

## 踩到的坑

### 1. `crypto selftest` 把 4 KB 的 console 线程栈踩穿

第一次跑 13 个自检后在打印 `>` 之后 HardFault（`pc=0x2401c430` 落在 `.bss`、`cfsr=0x00020000`
INVSTATE）。ECP/RSA/X.509 自检在调用链上用了 **4344 字节**栈，而 console 线程只有 4096。
把 `CMD_STACK_SIZE` 提到 12288 后 `threads` 显示 `console=4344/12288`，正常。TLS 线程
16 KB 在握手+数据后只用 2752 字节。

### 2. 关掉 TLS 1.0/1.1 后 `MBEDTLS_SSL_CBC_RECORD_SPLITTING` 触发 check_config

只留 TLS 1.2 时 `check_config.h` 报 `MBEDTLS_SSL_CBC_RECORD_SPLITTING defined, but not
all prerequisites`——它是 TLS 1.0 的 1/n-1 拆分，要一起关掉。

### 3. `MBEDTLS_ERR_NET_*` 在 `net_sockets.h` 里，即使 `MBEDTLS_NET_C` 关着也要包含

自己的 bio 回调需要 `MBEDTLS_ERR_NET_INVALID_CONTEXT` / `..._CONN_RESET` / `..._SEND_FAILED`
等错误码，它们在 `mbedtls/net_sockets.h` 顶部；不包含该头就只能在 `app_tls.c` 里手写常量。

### 4. NetXDuo 的包式接收 vs mbedTLS 的 5 字节记录头读取

mbedTLS 会先要 5 字节记录头、再要整条记录，而 `nx_tcp_socket_receive()` 给的是整包。
`tls_bio_recv` 里做了一个 24 KB 字节 FIFO：有空闲数据先拷贝；空的时候收一个包整包入
FIFO；2 s 没包返回 `WANT_READ`（顺手检查链路）；`NX_NOT_CONNECTED` 当 EOF。
发送侧用 0 等待的 `app_net_tcp_send()`，把 `NX_NO_PACKET` / `NX_WINDOW_OVERFLOW` /
`NX_TX_QUEUE_DEPTH` 映射成 `WANT_WRITE`，`WANT_*` 时 `tx_thread_sleep(1)` 重试——不要在
bio 回调里等 `NX_WAIT_FOREVER`，否则一条慢连接能把 TLS 线程钉死。

### 5. GCM 走的是 `AES_ECB` alt，不是 CRYP 的 GCM 模式

ST 没有给 H7 提供 `GCM_ALT`（`mbedtls_config.h` 里默认注释），所以 mbedTLS 用
`mbedtls_aes_crypt_ecb()` 逐块喂 CRYP——每 16 字节一次 HAL 调用/上下文切换，实测
23.4 Mbit/s（探针里 CRYP 原生 GCM 是 86.6 Mbit/s）。需要更快就写一个用
`HAL_CRYP_Encrypt` + `CRYP_AES_GCM` 的 `GCM_ALT`（字节序契约探针已给出）。

### 6. `nx_tcp_socket_peer_info_get()` 的端口参数是 `ULONG *`

第 3 个参数不是 `UINT *`；另外 `app_net.h` 里要先 `struct NX_TCP_SOCKET_STRUCT;` 前向声明，
否则原型里的结构体标签只在参数列表作用域，包含 `nx_api.h` 后报 conflicting types。

### 7. 静态堆放 D2 SRAM，别把 `.bss` 顶出 128 KB non-cacheable 窗口

链接脚本有 `ASSERT(_ebss <= 0x24020000)`；`crypto_heap`（128 KB）和 `tls`/`dtls`
线程栈都在 `.d2_cpu` 段（`0x30000000` 起），CPU-only，不经过 DMA，缓存一致性不用管。

### 8. 线程栈放在 non-cacheable 的 `.bss` 里会让 P-256 慢 23%

第一版只有 TLS、`tls_stack` 还在 `.bss`（落在 AXI SRAM 前 128 KB non-cacheable 窗口里），
100 次握手 mean 378 ms、TLS 载荷 23.4 Mbit/s；后来为了给 `dtls_stack` 腾 `.bss` 把两个
线程栈都挪到 D2（可缓存）后，同样的证书/代码变成 **mean 292 ms、28.1 Mbit/s**。
ECDH/ECDSA 的大整数运算频繁压栈，non-cacheable 栈的代价很明显。

### 9. DTLS 的收包超时与 timer 回调约定

- `f_recv_timeout` 超时要返回 **`MBEDTLS_ERR_SSL_TIMEOUT`**（不是 `WANT_READ`），
  mbedTLS 才会加倍超时并重传上一飞行；返回 `WANT_READ` 会让它原地等。
- timer 回调 `f_set_timer(ctx, int_ms, fin_ms)` / `f_get_timer(ctx)` 返回值是
  **-1 取消 / 0 都没到 / 1 过了中间点 / 2 过了终点**（不是"剩余毫秒"）。
- server 每次会话前要 `mbedtls_ssl_set_client_transport_id()`；cookie 用
  `mbedtls_ssl_conf_dtls_cookies(&conf, NULL, NULL, NULL)` 关掉（LAN 测试节点）。
- 会话干净结束后 5 s 内同一对端的尾包（close_notify/重传）要丢掉，否则会被当成新的
  ClientHello，报 `-0x7900 MBEDTLS_ERR_SSL_BAD_HS_CLIENT_HELLO` 并多记一个 `sess`。
- 忘了把 `dtls_io.sock` 指向 UDP socket 时，第一个 send 就返回 `-0x45`
  `MBEDTLS_ERR_NET_INVALID_CONTEXT`，`rx` 有数 `tx=0`。

### 10. 两个服务共用一个 mbedTLS 实例要串行

mbedTLS 没开 `MBEDTLS_THREADING_C`，`mbedtls_memory_buffer_alloc` 的静态堆和 ST alt
驱动的 CRYP/HASH 上下文都不是线程安全的，所以 `tls`、`dtls`、`crypto selftest` 三个
入口共用一个 TX_MUTEX（`app_crypto_lock()`）把整个会话串起来：一次只有一个加密会话。
（要做并发会话得开 `MBEDTLS_THREADING_ALT` 并用 ThreadX mutex 实现回调，或改用 NetX
Secure 的 nx_crypto 方法。）

### 11. 复位后经路由器的 3–13 s 收包窗口对 DTLS 影响更大

`openssl s_client -dtls1_2` 在阻塞 socket 上不会重传 ClientHello，复位后窗口里的第一个
报文丢了就一直等。测试前先 `ping` 通（或等 ~15 s）再发 DTLS；板子自己在窗口内
`net=up` 但在收到第一个 ARP/报文前不会回包。

## 构建 / 烧录 / 测试

```bash
cd NUCLEO-H753ZI_THREADX_Tx-TlsNode
make -j8
make flash
cd .. && PROJ=$PWD/NUCLEO-H753ZI_THREADX_Tx-TlsNode tools/board.sh run
tools/console.py                       # tls / crypto selftest / crypto heap / threads

python3 tools/tls_client.py                     # 握手 + 行协议 + 1 MiB 双向
python3 tools/tls_client.py --bytes 4194304
python3 tools/tls_client.py --cipher ECDHE-ECDSA-AES128-GCM-SHA256
python3 tools/tls_client.py --handshakes 100    # 握手成功率与耗时

# DTLS（openssl s_client 是 DTLS 客户端；Python 标准库 ssl 不支持 DTLS）
printf 'ping\nquit\n' | openssl s_client -dtls1_2 -connect 192.168.1.220:8444 -quiet \
        -cipher ECDHE-ECDSA-AES128-GCM-SHA256
```

## 下一步

1. **`GCM_ALT`**：把 TLS/DTLS 载荷从 28 Mbit/s 拉到探针量到的 ~86 Mbit/s（用 CRYP 的
   GCM 模式 + `CRYP_BYTE_SWAP`，字节序契约见 CRYP-Probe）。
2. **并发会话**：`MBEDTLS_THREADING_ALT`（ThreadX mutex 回调）或改用 NetX Secure 的
   nx_crypto 方法，解除"一次一个会话"的串行。
3. **握手耗时**：292 ms 都在软件 P-256（ECDHE + ECDSA 签名）；可选换 RSA-2048 证书对比、
   或会话复用（`MBEDTLS_SSL_SESSION_TICKETS` 已开，客户端需要 `-sess_out/-sess_in`）。
4. 路线 2 P3：IAP/双 Bank OTA（先把 P4 的 NVM 从 bank 2 sector 6/7 挪走）。
