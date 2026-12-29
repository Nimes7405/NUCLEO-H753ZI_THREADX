/**
  ******************************************************************************
  * @file    Core/Src/app_tls.c
  * @brief   mbedTLS TLS 1.2 server over a NetXDuo TCP socket (route 2 P2).
  *
  *   Transport: one NX_TCP_SOCKET listening on APP_TLS_PORT (8443), one
  *   session at a time. mbedTLS reaches the socket through
  *   mbedtls_ssl_set_bio() callbacks: NetXDuo hands TCP data over in packets
  *   while mbedTLS asks for 5-byte record headers as well as 16 KB records,
  *   so the receive side keeps a byte FIFO and the send side is non-blocking
  *   (WANT_WRITE when the TX window or packet pool is full).
  *
  *   Crypto: self-signed ECDSA P-256 certificate (tls_cert.h), ECDHE-ECDSA
  *   suites, AES-GCM through CRYP, SHA-256 through HASH, entropy from RNG.
  *
  *   Application protocol, one command per line after the handshake:
  *     ping\n         -> pong\n
  *     stat\n         -> stat conn=.. hs_ok=.. hs_fail=.. last_hs_ms=.. ..\n
  *     echo <text>\n  -> <text>\n
  *     stream <n>\n   -> <n bytes, byte i = i & 0xFF> then "done <n> <ms>\n"
  *     uplink <n>\n   <- <n bytes, byte i = i & 0xFF> then "ok <n> <ms>\n"
  *     quit\n         -> bye\n, close_notify, TCP disconnect
  ******************************************************************************
  */

#include "app_tls.h"
#include "app_console.h"
#include "app_crypto.h"
#include "app_net.h"
#include "app_stacks.h"
#include "tls_cert.h"
#include "main.h"

#include "nx_api.h"

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/pk.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#include <stdio.h>
#include <string.h>

#define TLS_THREAD_STACK     16384U
#define TLS_THREAD_PRIORITY  11U
#define TLS_WINDOW           4096U
#define TLS_RX_FIFO          24576U
#define TLS_RX_WAIT_TICKS    200U     /* 2 s per receive attempt, then WANT_READ */
#define TLS_LINE_MAX         256U
#define TLS_CHUNK            4096U

/* One TCP packet must fit in the FIFO when it is empty. */
typedef struct
{
  NX_TCP_SOCKET *sock;
  uint8_t        buf[TLS_RX_FIFO];
  uint32_t       head;
  uint32_t       tail;
  uint8_t        eof;
  uint8_t        io_error;
} tls_io_t;

static TX_THREAD    tls_thread;
/* CPU-only thread stack, kept out of .bss so the NetXDuo packet pool and
   the Ethernet descriptors stay inside the 128 KB non-cacheable AXI window. */
static uint8_t      tls_stack[TLS_THREAD_STACK]
    __attribute__((section(".d2_cpu"), aligned(8)));
static NX_TCP_SOCKET tls_socket;
static tls_io_t     tls_io;

static mbedtls_ssl_context      ssl;
static mbedtls_ssl_config       conf;
static mbedtls_x509_crt         srvcert;
static mbedtls_pk_context       pkey;
static mbedtls_entropy_context  entropy;
static mbedtls_ctr_drbg_context ctr_drbg;

static char    tls_line[TLS_LINE_MAX];
static uint8_t tls_pattern[TLS_CHUNK];
static uint8_t tls_rx_chunk[TLS_CHUNK];

static app_tls_stats_t stats;

static void tls_thread_entry(ULONG arg);

void app_tls_thread_init(void)
{
  app_stacks_bind(APP_STK_TLS, tls_stack, TLS_THREAD_STACK);
  if (tx_thread_create(&tls_thread, "tls", tls_thread_entry, 0,
                       tls_stack, TLS_THREAD_STACK,
                       TLS_THREAD_PRIORITY, TLS_THREAD_PRIORITY,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
}

void app_tls_get_stats(app_tls_stats_t *out)
{
  *out = stats;
}

/* ---- mbedTLS <-> NetXDuo socket ------------------------------------------ */

static void tls_report_error(const char *what, int ret)
{
  char errbuf[96];

  mbedtls_strerror(ret, errbuf, sizeof(errbuf));
  stats.errors++;
  stats.last_error = (uint32_t)(-ret);
  con_printf("tls: %s failed -0x%04x %s\r\n", what, (unsigned)(-ret), errbuf);
}

static int tls_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
  tls_io_t *io = (tls_io_t *)ctx;
  int rc;

  if ((io == NULL) || (io->sock == NULL))
  {
    return MBEDTLS_ERR_NET_INVALID_CONTEXT;
  }
  if (len == 0U)
  {
    return 0;
  }

  rc = app_net_tcp_send(io->sock, buf, (uint32_t)len, 0U);
  if (rc == 0)
  {
    stats.tx_bytes += (uint32_t)len;
    return (int)len;
  }
  if ((rc == NX_NO_PACKET) || (rc == NX_WINDOW_OVERFLOW) ||
      (rc == NX_TX_QUEUE_DEPTH))
  {
    return MBEDTLS_ERR_SSL_WANT_WRITE;
  }
  if (rc == NX_NOT_CONNECTED)
  {
    return MBEDTLS_ERR_NET_CONN_RESET;
  }
  stats.errors++;
  return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int tls_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
  tls_io_t *io = (tls_io_t *)ctx;

  if ((io == NULL) || (io->sock == NULL))
  {
    return MBEDTLS_ERR_NET_INVALID_CONTEXT;
  }

  for (;;)
  {
    uint32_t avail = io->tail - io->head;
    NX_PACKET *pkt = NX_NULL;
    UINT       status;

    if (avail > 0U)
    {
      uint32_t n = (len < avail) ? (uint32_t)len : avail;

      memcpy(buf, &io->buf[io->head], n);
      io->head += n;
      if (io->head == io->tail)
      {
        io->head = 0U;
        io->tail = 0U;
      }
      stats.rx_bytes += n;
      return (int)n;
    }

    if (io->eof != 0U)
    {
      return 0;
    }
    if (io->io_error != 0U)
    {
      return MBEDTLS_ERR_NET_RECV_FAILED;
    }

    status = nx_tcp_socket_receive(io->sock, &pkt, TLS_RX_WAIT_TICKS);
    if (status == NX_SUCCESS)
    {
      ULONG plen = pkt->nx_packet_length;
      ULONG copied = 0UL;

      if ((plen == 0UL) || (plen > sizeof(io->buf)))
      {
        nx_packet_release(pkt);
        io->io_error = 1U;
        return MBEDTLS_ERR_NET_RECV_FAILED;
      }
      if (nx_packet_data_extract_offset(pkt, 0UL, &io->buf[0], plen,
                                        &copied) != NX_SUCCESS)
      {
        copied = 0UL;
      }
      nx_packet_release(pkt);
      if (copied == 0UL)
      {
        io->io_error = 1U;
        return MBEDTLS_ERR_NET_RECV_FAILED;
      }
      io->tail = (uint32_t)copied;
      continue;
    }

    if (status == NX_NO_PACKET)
    {
      /* receive timed out: the caller re-enters and can check the link */
      return MBEDTLS_ERR_SSL_WANT_READ;
    }
    if (status == NX_NOT_CONNECTED)
    {
      io->eof = 1U;
      return 0;
    }
    io->io_error = 1U;
    return MBEDTLS_ERR_NET_RECV_FAILED;
  }
}

/* ---- mbedTLS setup ------------------------------------------------------- */

static int tls_mbedtls_init(void)
{
  static const char pers[] = "tlsnode";
  char errbuf[96];
  int  ret;

  mbedtls_ssl_init(&ssl);
  mbedtls_ssl_config_init(&conf);
  mbedtls_x509_crt_init(&srvcert);
  mbedtls_pk_init(&pkey);
  mbedtls_entropy_init(&entropy);
  mbedtls_ctr_drbg_init(&ctr_drbg);

  ret = mbedtls_x509_crt_parse(&srvcert, (const unsigned char *)TLS_CERT_PEM,
                               TLS_CERT_PEM_LEN);
  if (ret != 0)
  {
    goto fail;
  }

  ret = mbedtls_pk_parse_key(&pkey, (const unsigned char *)TLS_KEY_PEM,
                             TLS_KEY_PEM_LEN, NULL, 0);
  if (ret != 0)
  {
    goto fail;
  }

  ret = mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                              (const unsigned char *)pers, sizeof(pers) - 1U);
  if (ret != 0)
  {
    goto fail;
  }

  ret = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_SERVER,
                                    MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT);
  if (ret != 0)
  {
    goto fail;
  }

  mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &ctr_drbg);
  mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);

  ret = mbedtls_ssl_conf_own_cert(&conf, &srvcert, &pkey);
  if (ret != 0)
  {
    goto fail;
  }

  ret = mbedtls_ssl_setup(&ssl, &conf);
  if (ret != 0)
  {
    goto fail;
  }

  return 0;

fail:
  mbedtls_strerror(ret, errbuf, sizeof(errbuf));
  stats.errors++;
  stats.last_error = (uint32_t)(-ret);
  con_printf("tls: mbedTLS init failed -0x%04x %s\r\n", (unsigned)(-ret), errbuf);
  return -1;
}

/* ---- application protocol ------------------------------------------------ */

static int tls_send_all(const uint8_t *buf, uint32_t len)
{
  uint32_t off = 0U;

  while (off < len)
  {
    int ret = mbedtls_ssl_write(&ssl, buf + off, len - off);

    if (ret > 0)
    {
      off += (uint32_t)ret;
      continue;
    }
    if ((ret == MBEDTLS_ERR_SSL_WANT_READ) || (ret == MBEDTLS_ERR_SSL_WANT_WRITE))
    {
      tx_thread_sleep(1);
      continue;
    }
    return ret;
  }
  return 0;
}

/* mbedtls_ssl_read() wrapper that retries on WANT_*; returns bytes read,
   0 on EOF, negative mbedTLS error otherwise. */
static int tls_recv(uint8_t *buf, uint32_t len)
{
  for (;;)
  {
    int ret = mbedtls_ssl_read(&ssl, buf, len);

    if (ret >= 0)
    {
      return ret;
    }
    if (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
    {
      return 0;
    }
    if ((ret == MBEDTLS_ERR_SSL_WANT_READ) || (ret == MBEDTLS_ERR_SSL_WANT_WRITE))
    {
      if (app_net_link_up() == 0)
      {
        return -1;
      }
      continue;
    }
    return ret;
  }
}

static int tls_read_line(void)
{
  uint32_t n = 0U;

  for (;;)
  {
    uint8_t ch = 0U;
    int ret = tls_recv(&ch, 1U);

    if (ret == 1)
    {
      if ((ch == '\r') || (ch == '\n'))
      {
        if (n > 0U)
        {
          break;
        }
        continue;
      }
      if (n < (TLS_LINE_MAX - 1U))
      {
        tls_line[n++] = (char)ch;
      }
      continue;
    }
    if (ret == 0)
    {
      return 0;
    }
    if (ret < 0)
    {
      if (ret != -1)
      {
        tls_report_error("read", ret);
      }
      return -1;
    }
  }

  tls_line[n] = '\0';
  return (int)n;
}

static uint32_t tls_parse_u32(const char *s, int *ok)
{
  uint32_t v = 0U;
  uint32_t digits = 0U;

  *ok = 0;
  if ((s == NULL) || (*s == '\0'))
  {
    return 0U;
  }
  while ((*s >= '0') && (*s <= '9'))
  {
    v = (v * 10U) + (uint32_t)(*s - '0');
    digits++;
    if (v > 0x1000000UL)
    {
      return 0U;                 /* cap at 16 MiB */
    }
    s++;
  }
  if ((digits == 0U) || (*s != '\0'))
  {
    return 0U;
  }
  *ok = 1;
  return v;
}

static uint32_t tls_cycles_to_ms(uint32_t cycles)
{
  return cycles / (SystemCoreClock / 1000UL);
}

static void tls_do_stream(uint32_t total)
{
  char tail[48];
  uint32_t t0 = DWT->CYCCNT;
  uint32_t sent = 0U;
  int len;

  while (sent < total)
  {
    uint32_t chunk = total - sent;
    int ret;

    if (chunk > TLS_CHUNK)
    {
      chunk = TLS_CHUNK;
    }
    ret = tls_send_all(tls_pattern, chunk);
    if (ret != 0)
    {
      tls_report_error("stream write", ret);
      return;
    }
    sent += chunk;
  }

  stats.last_stream_bytes = total;
  stats.last_stream_ms = tls_cycles_to_ms(DWT->CYCCNT - t0);
  len = snprintf(tail, sizeof(tail), "done %lu %lu\n",
                 (unsigned long)total, (unsigned long)stats.last_stream_ms);
  if (len > 0)
  {
    (void)tls_send_all((const uint8_t *)tail, (uint32_t)len);
  }
}

static void tls_do_uplink(uint32_t total)
{
  char tail[64];
  uint32_t t0 = DWT->CYCCNT;
  uint32_t got = 0U;
  uint32_t bad = 0U;
  int len;

  while (got < total)
  {
    uint32_t want = total - got;
    int ret;

    if (want > TLS_CHUNK)
    {
      want = TLS_CHUNK;
    }
    ret = tls_recv(tls_rx_chunk, want);
    if (ret <= 0)
    {
      if (ret < 0)
      {
        tls_report_error("uplink read", ret);
      }
      return;
    }
    for (int i = 0; i < ret; i++)
    {
      if (tls_rx_chunk[i] != (uint8_t)((got + (uint32_t)i) & 0xFFU))
      {
        bad++;
      }
    }
    got += (uint32_t)ret;
  }

  stats.last_uplink_bytes = total;
  stats.last_uplink_ms = tls_cycles_to_ms(DWT->CYCCNT - t0);
  len = snprintf(tail, sizeof(tail), "ok %lu %lu %s\n",
                 (unsigned long)total, (unsigned long)stats.last_uplink_ms,
                 (bad == 0U) ? "pattern" : "badpattern");
  if (len > 0)
  {
    (void)tls_send_all((const uint8_t *)tail, (uint32_t)len);
  }
}

static void tls_do_stat(void)
{
  char resp[192];
  int len;

  len = snprintf(resp, sizeof(resp),
                 "stat conn=%lu hs_ok=%lu hs_fail=%lu last_hs_ms=%lu "
                 "rx=%lu tx=%lu err=%lu\n",
                 (unsigned long)stats.connections,
                 (unsigned long)stats.handshakes_ok,
                 (unsigned long)stats.handshakes_fail,
                 (unsigned long)tls_cycles_to_ms(stats.hs_last_cycles),
                 (unsigned long)stats.rx_bytes,
                 (unsigned long)stats.tx_bytes,
                 (unsigned long)stats.errors);
  if (len > 0)
  {
    (void)tls_send_all((const uint8_t *)resp, (uint32_t)len);
  }
}

static void tls_close_notify(void)
{
  for (int i = 0; i < 20; i++)
  {
    int ret = mbedtls_ssl_close_notify(&ssl);

    if ((ret != MBEDTLS_ERR_SSL_WANT_READ) && (ret != MBEDTLS_ERR_SSL_WANT_WRITE))
    {
      break;
    }
    tx_thread_sleep(1);
  }
}

static void tls_serve_session(void)
{
  int ret;
  uint32_t t0;
  uint32_t cycles;
  const char *ciphersuite;

  tls_io.sock = &tls_socket;
  tls_io.head = 0U;
  tls_io.tail = 0U;
  tls_io.eof = 0U;
  tls_io.io_error = 0U;

  (void)mbedtls_ssl_session_reset(&ssl);
  mbedtls_ssl_set_bio(&ssl, &tls_io, tls_bio_send, tls_bio_recv, NULL);

  t0 = DWT->CYCCNT;
  while ((ret = mbedtls_ssl_handshake(&ssl)) != 0)
  {
    if ((ret != MBEDTLS_ERR_SSL_WANT_READ) && (ret != MBEDTLS_ERR_SSL_WANT_WRITE))
    {
      tls_report_error("handshake", ret);
      stats.handshakes_fail++;
      return;
    }
    if (app_net_link_up() == 0)
    {
      stats.handshakes_fail++;
      return;
    }
  }
  cycles = DWT->CYCCNT - t0;

  stats.handshakes_ok++;
  stats.hs_last_cycles = cycles;
  if ((stats.hs_min_cycles == 0U) || (cycles < stats.hs_min_cycles))
  {
    stats.hs_min_cycles = cycles;
  }
  if (cycles > stats.hs_max_cycles)
  {
    stats.hs_max_cycles = cycles;
  }

  ciphersuite = mbedtls_ssl_get_ciphersuite(&ssl);
  (void)snprintf(stats.cipher, sizeof(stats.cipher), "%s",
                 (ciphersuite != NULL) ? ciphersuite : "?");
  con_printf("tls: handshake ok %s %s in %lu ms\r\n",
             mbedtls_ssl_get_version(&ssl), stats.cipher,
             (unsigned long)tls_cycles_to_ms(cycles));

  for (;;)
  {
    int n = tls_read_line();

    if (n <= 0)
    {
      break;
    }

    if (strcmp(tls_line, "ping") == 0)
    {
      (void)tls_send_all((const uint8_t *)"pong\n", 5U);
    }
    else if (strcmp(tls_line, "stat") == 0)
    {
      tls_do_stat();
    }
    else if (strncmp(tls_line, "echo ", 5) == 0)
    {
      uint32_t len = (uint32_t)strlen(tls_line + 5);

      if ((tls_send_all((const uint8_t *)(tls_line + 5), len) != 0) ||
          (tls_send_all((const uint8_t *)"\n", 1U) != 0))
      {
        break;
      }
    }
    else if (strncmp(tls_line, "stream ", 7) == 0)
    {
      int ok = 0;
      uint32_t total = tls_parse_u32(tls_line + 7, &ok);

      if ((ok != 0) && (total > 0U))
      {
        tls_do_stream(total);
      }
      else
      {
        (void)tls_send_all((const uint8_t *)"err stream\n", 11U);
      }
    }
    else if (strncmp(tls_line, "uplink ", 7) == 0)
    {
      int ok = 0;
      uint32_t total = tls_parse_u32(tls_line + 7, &ok);

      if ((ok != 0) && (total > 0U))
      {
        tls_do_uplink(total);
      }
      else
      {
        (void)tls_send_all((const uint8_t *)"err uplink\n", 11U);
      }
    }
    else if (strcmp(tls_line, "quit") == 0)
    {
      (void)tls_send_all((const uint8_t *)"bye\n", 4U);
      break;
    }
    else
    {
      (void)tls_send_all((const uint8_t *)"err unknown\n", 12U);
    }
  }

  tls_close_notify();
}

/* ---- thread -------------------------------------------------------------- */

static void tls_thread_entry(ULONG arg)
{
  NX_IP *ip;
  UINT   status;

  (void)arg;

  for (uint32_t i = 0U; i < TLS_CHUNK; i++)
  {
    tls_pattern[i] = (uint8_t)i;
  }

  while (net_dbg_up == 0U)
  {
    tx_thread_sleep(10);
  }

  if (tls_mbedtls_init() != 0)
  {
    con_printf("tls: server disabled (mbedTLS init failed)\r\n");
    for (;;)
    {
      tx_thread_sleep(100);
    }
  }

  ip = app_net_ip_instance();
  status = nx_tcp_socket_create(ip, &tls_socket, "tls", NX_IP_NORMAL,
                                NX_FRAGMENT_OKAY, NX_IP_TIME_TO_LIVE,
                                TLS_WINDOW, NX_NULL, NX_NULL);
  if (status == NX_SUCCESS)
  {
    status = nx_tcp_server_socket_listen(ip, APP_TLS_PORT, &tls_socket,
                                         2U, NX_NULL);
  }
  if (status != NX_SUCCESS)
  {
    stats.errors++;
    stats.last_error = (uint32_t)status;
    con_printf("tls: listen setup failed status=0x%lx\r\n", (unsigned long)status);
    for (;;)
    {
      tx_thread_sleep(100);
    }
  }

  stats.port = APP_TLS_PORT;
  stats.listening = 1U;
  con_printf("tls: TLS 1.2 server on port %u (ECDSA P-256, AES-GCM/SHA-256)\r\n",
             (unsigned)APP_TLS_PORT);

  for (;;)
  {
    ULONG peer_ip = 0UL;
    ULONG peer_port = 0UL;

    status = nx_tcp_server_socket_accept(&tls_socket, 10);
    if (status != NX_SUCCESS)
    {
      tx_thread_sleep(1);
      continue;
    }

    stats.connections++;
    stats.active = 1U;
    if (nx_tcp_socket_peer_info_get(&tls_socket, &peer_ip, &peer_port) == NX_SUCCESS)
    {
      stats.last_client = (uint32_t)peer_ip;
      (void)peer_port;
    }

    if (app_crypto_lock(TX_WAIT_FOREVER) != 0)
    {
      (void)nx_tcp_socket_disconnect(&tls_socket, 100);
      (void)nx_tcp_server_socket_unaccept(&tls_socket);
      (void)nx_tcp_server_socket_relisten(ip, APP_TLS_PORT, &tls_socket);
      continue;
    }
    tls_serve_session();
    app_crypto_unlock();

    stats.active = 0U;
    (void)nx_tcp_socket_disconnect(&tls_socket, 100);
    (void)nx_tcp_server_socket_unaccept(&tls_socket);
    status = nx_tcp_server_socket_relisten(ip, APP_TLS_PORT, &tls_socket);
    if (status != NX_SUCCESS)
    {
      stats.errors++;
      stats.last_error = (uint32_t)status;
      con_printf("tls: relisten failed status=0x%lx\r\n", (unsigned long)status);
      tx_thread_sleep(10);
    }
  }
}
