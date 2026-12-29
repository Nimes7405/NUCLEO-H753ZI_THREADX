/**
  ******************************************************************************
  * @file    Core/Src/app_dtls.c
  * @brief   mbedTLS DTLS 1.2 server over a NetXDuo UDP socket (route 2 P2).
  *
  *   Connectionless: the thread blocks on nx_udp_socket_receive() until the
  *   first datagram of a new peer arrives, latches that peer's address and
  *   runs mbedtls_ssl_handshake() on the DATAGRAM transport. Retransmissions
  *   are driven by mbedTLS: the recv callback waits on the UDP socket and
  *   returns MBEDTLS_ERR_SSL_TIMEOUT when nothing arrives, and the timer
  *   callbacks (HAL_GetTick based) give mbedTLS the intermediate/final delays
  *   it asks for.
  *
  *   Cookies are disabled (test node on a LAN), handshake timeout 1..8 s and
  *   a 30 s idle timeout drop the session and go back to waiting for a peer.
  *
  *   Application protocol (same line style as the TLS server):
  *     ping\n         -> pong\n
  *     stat\n         -> stat sess=.. hs_ok=.. hs_fail=.. last_hs_ms=.. rx=.. tx=..\n
  *     echo <text>\n  -> <text>\n
  *     quit\n         -> bye\n, close_notify
  ******************************************************************************
  */

#include "app_dtls.h"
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

#define DTLS_THREAD_STACK     16384U
#define DTLS_THREAD_PRIORITY  12U
#define DTLS_RX_MAX           2048U
#define DTLS_LINE_MAX         256U
#define DTLS_IDLE_MS          30000U
#define DTLS_RECV_TIMEOUT_MS  1000U

typedef struct
{
  uint32_t start_ms;
  uint32_t int_ms;
  uint32_t fin_ms;
} dtls_timer_t;

typedef struct
{
  NX_UDP_SOCKET *sock;
  uint32_t       peer_ip;
  uint16_t       peer_port;
  uint8_t        peer_set;
  uint8_t        pending_valid;
  uint8_t        pending[DTLS_RX_MAX];
  uint32_t       pending_len;
  dtls_timer_t   timer;
} dtls_io_t;

static TX_THREAD     dtls_thread;
static uint8_t       dtls_stack[DTLS_THREAD_STACK]
    __attribute__((section(".d2_cpu"), aligned(8)));
static NX_UDP_SOCKET dtls_socket;
static dtls_io_t     dtls_io;

static mbedtls_ssl_context      dssl;
static mbedtls_ssl_config       dconf;
static mbedtls_x509_crt         dcert;
static mbedtls_pk_context       dpkey;
static mbedtls_entropy_context  dentropy;
static mbedtls_ctr_drbg_context ddrbg;

static char dtls_line[DTLS_LINE_MAX];
static app_dtls_stats_t stats;

static void dtls_thread_entry(ULONG arg);

void app_dtls_thread_init(void)
{
  app_stacks_bind(APP_STK_DTLS, dtls_stack, DTLS_THREAD_STACK);
  if (tx_thread_create(&dtls_thread, "dtls", dtls_thread_entry, 0,
                       dtls_stack, DTLS_THREAD_STACK,
                       DTLS_THREAD_PRIORITY, DTLS_THREAD_PRIORITY,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
}

void app_dtls_get_stats(app_dtls_stats_t *out)
{
  *out = stats;
}

static void dtls_report_error(const char *what, int ret)
{
  char errbuf[96];

  mbedtls_strerror(ret, errbuf, sizeof(errbuf));
  stats.errors++;
  stats.last_error = (uint32_t)(-ret);
  con_printf("dtls: %s failed -0x%04x %s\r\n", what, (unsigned)(-ret), errbuf);
}

/* ---- timers (HAL_GetTick, 1 ms) ------------------------------------------ */

static void dtls_set_timer(void *ctx, uint32_t int_ms, uint32_t fin_ms)
{
  dtls_timer_t *t = (dtls_timer_t *)ctx;

  t->start_ms = HAL_GetTick();
  t->int_ms = int_ms;
  t->fin_ms = fin_ms;
}

static int dtls_get_timer(void *ctx)
{
  const dtls_timer_t *t = (const dtls_timer_t *)ctx;
  uint32_t elapsed;

  if (t->fin_ms == 0U)
  {
    return -1;
  }
  elapsed = HAL_GetTick() - t->start_ms;
  if (elapsed >= t->fin_ms)
  {
    return 2;
  }
  if (elapsed >= t->int_ms)
  {
    return 1;
  }
  return 0;
}

/* ---- mbedTLS <-> NetXDuo UDP socket -------------------------------------- */

static int dtls_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
  dtls_io_t *io = (dtls_io_t *)ctx;
  int rc;

  if ((io == NULL) || (io->sock == NULL) || (io->peer_set == 0U))
  {
    return MBEDTLS_ERR_NET_INVALID_CONTEXT;
  }
  rc = app_net_udp_send(io->sock, buf, (uint32_t)len, io->peer_ip, io->peer_port);
  if (rc == 0)
  {
    stats.tx_bytes += (uint32_t)len;
    return (int)len;
  }
  if ((rc == NX_NO_PACKET) || (rc == NX_TX_QUEUE_DEPTH))
  {
    return MBEDTLS_ERR_SSL_WANT_WRITE;
  }
  stats.errors++;
  return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int dtls_bio_recv_timeout(void *ctx, unsigned char *buf, size_t len,
                                 uint32_t timeout_ms)
{
  dtls_io_t *io = (dtls_io_t *)ctx;
  uint32_t deadline;

  if (io == NULL)
  {
    return MBEDTLS_ERR_NET_INVALID_CONTEXT;
  }

  if (io->pending_valid != 0U)
  {
    uint32_t n = io->pending_len;

    io->pending_valid = 0U;
    if (n > len)
    {
      n = (uint32_t)len;
    }
    memcpy(buf, io->pending, n);
    stats.rx_bytes += n;
    return (int)n;
  }

  deadline = HAL_GetTick() + timeout_ms;

  for (;;)
  {
    NX_PACKET *pkt = NX_NULL;
    uint32_t now = HAL_GetTick();
    uint32_t ticks;
    UINT status;

    if ((int32_t)(deadline - now) <= 0)
    {
      return MBEDTLS_ERR_SSL_TIMEOUT;
    }
    ticks = ((deadline - now) + 9U) / 10U;      /* ms -> 100 Hz ticks */
    if (ticks == 0U)
    {
      ticks = 1U;
    }

    status = nx_udp_socket_receive(io->sock, &pkt, (ULONG)ticks);
    if (status == NX_NO_PACKET)
    {
      return MBEDTLS_ERR_SSL_TIMEOUT;
    }
    if (status != NX_SUCCESS)
    {
      stats.errors++;
      return MBEDTLS_ERR_NET_RECV_FAILED;
    }

    {
      ULONG src_ip = 0UL;
      UINT  protocol = 0U;
      UINT  src_port = 0U;
      UINT  if_index = 0U;
      ULONG plen = pkt->nx_packet_length;
      ULONG copied = 0UL;

      if ((nx_udp_packet_info_extract(pkt, &src_ip, &protocol, &src_port,
                                      &if_index) == NX_SUCCESS) &&
          (io->peer_set != 0U) &&
          (((uint32_t)src_ip == io->peer_ip) &&
           ((uint16_t)src_port == io->peer_port)) &&
          (plen > 0UL))
      {
        if (nx_packet_data_extract_offset(pkt, 0UL, buf, plen, &copied) != NX_SUCCESS)
        {
          copied = 0UL;
        }
        if (copied > len)
        {
          copied = (ULONG)len;
        }
      }
      nx_packet_release(pkt);

      if (copied == 0UL)
      {
        continue;                 /* not for this session: keep waiting */
      }
      stats.rx_bytes += (uint32_t)copied;
      return (int)copied;
    }
  }
}

/* ---- mbedTLS setup ------------------------------------------------------- */

static int dtls_mbedtls_init(void)
{
  static const char pers[] = "dtlsnode";
  char errbuf[96];
  int  ret;

  mbedtls_ssl_init(&dssl);
  mbedtls_ssl_config_init(&dconf);
  mbedtls_x509_crt_init(&dcert);
  mbedtls_pk_init(&dpkey);
  mbedtls_entropy_init(&dentropy);
  mbedtls_ctr_drbg_init(&ddrbg);

  ret = mbedtls_x509_crt_parse(&dcert, (const unsigned char *)TLS_CERT_PEM,
                               TLS_CERT_PEM_LEN);
  if (ret != 0)
  {
    goto fail;
  }

  ret = mbedtls_pk_parse_key(&dpkey, (const unsigned char *)TLS_KEY_PEM,
                             TLS_KEY_PEM_LEN, NULL, 0);
  if (ret != 0)
  {
    goto fail;
  }

  ret = mbedtls_ctr_drbg_seed(&ddrbg, mbedtls_entropy_func, &dentropy,
                              (const unsigned char *)pers, sizeof(pers) - 1U);
  if (ret != 0)
  {
    goto fail;
  }

  ret = mbedtls_ssl_config_defaults(&dconf, MBEDTLS_SSL_IS_SERVER,
                                    MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT);
  if (ret != 0)
  {
    goto fail;
  }

  mbedtls_ssl_conf_rng(&dconf, mbedtls_ctr_drbg_random, &ddrbg);
  mbedtls_ssl_conf_authmode(&dconf, MBEDTLS_SSL_VERIFY_NONE);
  mbedtls_ssl_conf_dtls_cookies(&dconf, NULL, NULL, NULL);
  mbedtls_ssl_conf_handshake_timeout(&dconf, 1000U, 8000U);
  mbedtls_ssl_conf_read_timeout(&dconf, DTLS_RECV_TIMEOUT_MS);

  ret = mbedtls_ssl_conf_own_cert(&dconf, &dcert, &dpkey);
  if (ret != 0)
  {
    goto fail;
  }

  ret = mbedtls_ssl_setup(&dssl, &dconf);
  if (ret != 0)
  {
    goto fail;
  }

  return 0;

fail:
  mbedtls_strerror(ret, errbuf, sizeof(errbuf));
  stats.errors++;
  stats.last_error = (uint32_t)(-ret);
  con_printf("dtls: mbedTLS init failed -0x%04x %s\r\n", (unsigned)(-ret), errbuf);
  return -1;
}

/* ---- application protocol ------------------------------------------------ */

static int dtls_send_all(const uint8_t *buf, uint32_t len)
{
  uint32_t off = 0U;

  while (off < len)
  {
    int ret = mbedtls_ssl_write(&dssl, buf + off, len - off);

    if (ret > 0)
    {
      off += (uint32_t)ret;
      continue;
    }
    if ((ret == MBEDTLS_ERR_SSL_WANT_READ) || (ret == MBEDTLS_ERR_SSL_WANT_WRITE) ||
        (ret == MBEDTLS_ERR_SSL_TIMEOUT))
    {
      tx_thread_sleep(1);
      continue;
    }
    return ret;
  }
  return 0;
}

/* Returns 1 for a byte, 0 on EOF, -2 on idle timeout, <0 other error. */
static int dtls_recv_byte(uint8_t *ch, uint32_t *last_rx_ms)
{
  int ret = mbedtls_ssl_read(&dssl, ch, 1U);

  if (ret == 1)
  {
    *last_rx_ms = HAL_GetTick();
    return 1;
  }
  if ((ret == 0) || (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY))
  {
    return 0;
  }
  if ((ret == MBEDTLS_ERR_SSL_WANT_READ) || (ret == MBEDTLS_ERR_SSL_WANT_WRITE) ||
      (ret == MBEDTLS_ERR_SSL_TIMEOUT))
  {
    if ((HAL_GetTick() - *last_rx_ms) >= DTLS_IDLE_MS)
    {
      return -2;
    }
    return -1;
  }
  return ret;
}

static int dtls_read_line(uint32_t *last_rx_ms)
{
  uint32_t n = 0U;

  for (;;)
  {
    uint8_t ch = 0U;
    int ret = dtls_recv_byte(&ch, last_rx_ms);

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
      if (n < (DTLS_LINE_MAX - 1U))
      {
        dtls_line[n++] = (char)ch;
      }
      continue;
    }
    if (ret == 0)
    {
      return 0;
    }
    if (ret == -1)
    {
      continue;                   /* receive timeout: wait for the next one */
    }
    if (ret == -2)
    {
      return -2;
    }
    dtls_report_error("read", ret);
    return -1;
  }

  dtls_line[n] = '\0';
  return (int)n;
}

static void dtls_do_stat(void)
{
  char resp[192];
  int len;

  len = snprintf(resp, sizeof(resp),
                 "stat sess=%lu hs_ok=%lu hs_fail=%lu last_hs_ms=%lu "
                 "rx=%lu tx=%lu err=%lu\n",
                 (unsigned long)stats.sessions,
                 (unsigned long)stats.handshakes_ok,
                 (unsigned long)stats.handshakes_fail,
                 (unsigned long)(stats.hs_last_cycles / (SystemCoreClock / 1000UL)),
                 (unsigned long)stats.rx_bytes,
                 (unsigned long)stats.tx_bytes,
                 (unsigned long)stats.errors);
  if (len > 0)
  {
    (void)dtls_send_all((const uint8_t *)resp, (uint32_t)len);
  }
}

static void dtls_close_notify(void)
{
  for (int i = 0; i < 10; i++)
  {
    int ret = mbedtls_ssl_close_notify(&dssl);

    if ((ret != MBEDTLS_ERR_SSL_WANT_READ) && (ret != MBEDTLS_ERR_SSL_WANT_WRITE) &&
        (ret != MBEDTLS_ERR_SSL_TIMEOUT))
    {
      break;
    }
    tx_thread_sleep(1);
  }
}

/* Returns 0 when the session ended through quit/close_notify, -1 when the
   handshake failed (the caller then keeps listening for a fresh ClientHello). */
static int dtls_serve_session(void)
{
  uint8_t id[6];
  uint32_t t0;
  uint32_t cycles;
  uint32_t last_rx_ms;
  int ret;

  id[0] = (uint8_t)((dtls_io.peer_ip >> 24) & 0xFFU);
  id[1] = (uint8_t)((dtls_io.peer_ip >> 16) & 0xFFU);
  id[2] = (uint8_t)((dtls_io.peer_ip >> 8) & 0xFFU);
  id[3] = (uint8_t)(dtls_io.peer_ip & 0xFFU);
  id[4] = (uint8_t)((dtls_io.peer_port >> 8) & 0xFFU);
  id[5] = (uint8_t)(dtls_io.peer_port & 0xFFU);

  (void)mbedtls_ssl_session_reset(&dssl);
  (void)mbedtls_ssl_set_client_transport_id(&dssl, id, sizeof(id));
  mbedtls_ssl_set_timer_cb(&dssl, &dtls_io.timer, dtls_set_timer, dtls_get_timer);
  mbedtls_ssl_set_bio(&dssl, &dtls_io, dtls_bio_send, NULL, dtls_bio_recv_timeout);

  t0 = DWT->CYCCNT;
  for (;;)
  {
    ret = mbedtls_ssl_handshake(&dssl);
    if (ret == 0)
    {
      break;
    }
    if ((ret == MBEDTLS_ERR_SSL_WANT_READ) || (ret == MBEDTLS_ERR_SSL_WANT_WRITE))
    {
      continue;
    }
    dtls_report_error("handshake", ret);
    stats.handshakes_fail++;
    return -1;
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

  {
    const char *cs = mbedtls_ssl_get_ciphersuite(&dssl);
    (void)snprintf(stats.cipher, sizeof(stats.cipher), "%s",
                   (cs != NULL) ? cs : "?");
  }
  con_printf("dtls: handshake ok %s %s in %lu ms\r\n", mbedtls_ssl_get_version(&dssl),
             stats.cipher, (unsigned long)(cycles / (SystemCoreClock / 1000UL)));

  last_rx_ms = HAL_GetTick();
  for (;;)
  {
    int n = dtls_read_line(&last_rx_ms);

    if (n <= 0)
    {
      break;
    }
    if (strcmp(dtls_line, "ping") == 0)
    {
      (void)dtls_send_all((const uint8_t *)"pong\n", 5U);
    }
    else if (strcmp(dtls_line, "stat") == 0)
    {
      dtls_do_stat();
    }
    else if (strncmp(dtls_line, "echo ", 5) == 0)
    {
      uint32_t len = (uint32_t)strlen(dtls_line + 5);

      if ((dtls_send_all((const uint8_t *)(dtls_line + 5), len) != 0) ||
          (dtls_send_all((const uint8_t *)"\n", 1U) != 0))
      {
        break;
      }
    }
    else if (strcmp(dtls_line, "quit") == 0)
    {
      (void)dtls_send_all((const uint8_t *)"bye\n", 4U);
      break;
    }
    else
    {
      (void)dtls_send_all((const uint8_t *)"err unknown\n", 12U);
    }
  }

  dtls_close_notify();
  return 0;
}

/* ---- thread -------------------------------------------------------------- */

static void dtls_thread_entry(ULONG arg)
{
  NX_IP *ip;
  UINT   status;

  (void)arg;

  while (net_dbg_up == 0U)
  {
    tx_thread_sleep(10);
  }

  if (dtls_mbedtls_init() != 0)
  {
    con_printf("dtls: server disabled (mbedTLS init failed)\r\n");
    for (;;)
    {
      tx_thread_sleep(100);
    }
  }

  ip = app_net_ip_instance();
  status = nx_udp_socket_create(ip, &dtls_socket, "dtls", NX_IP_NORMAL,
                                NX_FRAGMENT_OKAY, NX_IP_TIME_TO_LIVE, 8U);
  if (status == NX_SUCCESS)
  {
    status = nx_udp_socket_bind(&dtls_socket, APP_DTLS_PORT, NX_WAIT_FOREVER);
  }
  if (status != NX_SUCCESS)
  {
    stats.errors++;
    stats.last_error = (uint32_t)status;
    con_printf("dtls: bind failed status=0x%lx\r\n", (unsigned long)status);
    for (;;)
    {
      tx_thread_sleep(100);
    }
  }

  dtls_io.sock = &dtls_socket;
  stats.port = APP_DTLS_PORT;
  stats.listening = 1U;
  con_printf("dtls: DTLS 1.2 server on UDP port %u (ECDSA P-256, no cookies)\r\n",
             (unsigned)APP_DTLS_PORT);

  {
    uint32_t quiet_ip = 0U;
    uint16_t quiet_port = 0U;
    uint32_t quiet_until = 0U;

  for (;;)
  {
    NX_PACKET *pkt = NX_NULL;
    ULONG src_ip = 0UL;
    UINT  protocol = 0U;
    UINT  src_port = 0U;
    UINT  if_index = 0U;
    ULONG plen;
    ULONG copied = 0UL;

    status = nx_udp_socket_receive(&dtls_socket, &pkt, NX_WAIT_FOREVER);
    if (status != NX_SUCCESS)
    {
      continue;
    }

    plen = pkt->nx_packet_length;
    if ((nx_udp_packet_info_extract(pkt, &src_ip, &protocol, &src_port,
                                    &if_index) != NX_SUCCESS) ||
        (plen == 0UL) || (plen > sizeof(dtls_io.pending)) ||
        (nx_packet_data_extract_offset(pkt, 0UL, dtls_io.pending, plen,
                                       &copied) != NX_SUCCESS) ||
        (copied != plen))
    {
      nx_packet_release(pkt);
      continue;
    }
    nx_packet_release(pkt);

    /* A close_notify (or a retransmitted flight) from a peer that just
       finished cleanly is not a new handshake: drop it for a few seconds
       instead of failing a fresh ClientHello parse on it. */
    if ((quiet_until != 0U) && ((int32_t)(quiet_until - HAL_GetTick()) > 0) &&
        ((uint32_t)src_ip == quiet_ip) && ((uint16_t)src_port == quiet_port))
    {
      continue;
    }

    dtls_io.peer_ip = (uint32_t)src_ip;
    dtls_io.peer_port = (uint16_t)src_port;
    dtls_io.peer_set = 1U;
    dtls_io.pending_len = (uint32_t)copied;
    dtls_io.pending_valid = 1U;

    stats.sessions++;
    stats.active = 1U;
    stats.last_client = (uint32_t)src_ip;

    if (app_crypto_lock(TX_WAIT_FOREVER) == 0)
    {
      if (dtls_serve_session() == 0)
      {
        quiet_ip = (uint32_t)src_ip;
        quiet_port = (uint16_t)src_port;
        quiet_until = HAL_GetTick() + 5000U;
      }
      app_crypto_unlock();
    }
    else
    {
      stats.handshakes_fail++;
    }

    stats.active = 0U;
    dtls_io.peer_set = 0U;
    dtls_io.pending_valid = 0U;
  }
  }
}
