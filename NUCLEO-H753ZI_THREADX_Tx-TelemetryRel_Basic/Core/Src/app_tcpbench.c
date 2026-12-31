#include "app_tcpbench.h"
#include "app_console.h"
#include "app_eth.h"
#include "app_net.h"
#include "app_stacks.h"
#include "app_watchdog.h"
#include "main.h"

#include "nx_api.h"
#include <string.h>

#define TCPBENCH_STACK_SIZE  3072U
#define TCPBENCH_PRIORITY    11U
#define TCPBENCH_WINDOW      8192U
#define TCPBENCH_REQ_LEN     12U
#define TCPBENCH_RSP_LEN     16U
#define TCPBENCH_IO_TIMEOUT  60000U   /* hard cap on one transfer, ms */
#define TCPBENCH_IO_STALL_MS 3000U    /* no progress for this long = peer gone */
/* Leave 2 of the 8 MAC TX descriptors as headroom: the IP thread releases
   them after TX-complete (about 117 us per 1460-byte frame at 100 Mbit), while
   this loop queues frames in microseconds. */
#define TCPBENCH_TX_IN_USE_MAX 6U

static TX_THREAD    tcpbench_thread;
static uint8_t      tcpbench_stack[TCPBENCH_STACK_SIZE];
static NX_TCP_SOCKET tcpbench_socket;

static uint8_t tcpbench_tx_buf[APP_TCPBENCH_CHUNK];
static uint32_t tcpbench_tx_buf_ready;

static volatile uint32_t tcpbench_listening;
static uint32_t tcpbench_connections;
static uint32_t tcpbench_sink_runs;
static uint32_t tcpbench_source_runs;
static uint32_t tcpbench_last_bytes;
static uint32_t tcpbench_last_ms;
static uint32_t tcpbench_errors;
static uint32_t tcpbench_last_status;

static void tcp_put_u32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)((v >> 8) & 0xFFU);
  p[2] = (uint8_t)((v >> 16) & 0xFFU);
  p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint32_t tcp_get_u32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void app_tcpbench_thread_init(void)
{
  app_stacks_bind(APP_STK_TCP, tcpbench_stack, TCPBENCH_STACK_SIZE);
  if (tx_thread_create(&tcpbench_thread, "tcp", app_tcpbench_thread_entry, 0,
                       tcpbench_stack, TCPBENCH_STACK_SIZE,
                       TCPBENCH_PRIORITY, TCPBENCH_PRIORITY,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
}

static void tcpbench_fill_pattern(void)
{
  if (tcpbench_tx_buf_ready != 0U)
  {
    return;
  }
  for (uint32_t i = 0U; i < APP_TCPBENCH_CHUNK; i++)
  {
    tcpbench_tx_buf[i] = (uint8_t)(0xA5U ^ (uint8_t)(i & 0xFFU));
  }
  tcpbench_tx_buf_ready = 1U;
}

/* Read exactly `need` bytes from the TCP stream.  Any bytes past `need` in the
   same packet would be lost, which is why the client waits for the ready
   response before sending the payload. */
static int tcpbench_recv_exact(NX_TCP_SOCKET *sock, uint8_t *dst, uint32_t need,
                               uint32_t timeout_ms)
{
  uint32_t got = 0U;
  uint32_t t0 = HAL_GetTick();

  while (got < need)
  {
    NX_PACKET *pkt = NX_NULL;

    app_hb_mark(APP_HB_TCP);
    if (nx_tcp_socket_receive(sock, &pkt, 10) == NX_SUCCESS)
    {
      ULONG len = pkt->nx_packet_length;
      ULONG want = (ULONG)(need - got);
      ULONG copied = 0UL;

      if (want > len)
      {
        want = len;
      }
      if (nx_packet_data_extract_offset(pkt, 0UL, dst + got, want, &copied) != NX_SUCCESS)
      {
        copied = 0UL;
      }
      nx_packet_release(pkt);
      got += (uint32_t)copied;
      if (copied == 0UL)
      {
        return -1;
      }
    }
    else if ((HAL_GetTick() - t0) >= ((timeout_ms < TCPBENCH_IO_STALL_MS) ?
                                     timeout_ms : TCPBENCH_IO_STALL_MS))
    {
      return -1;
    }
  }
  return 0;
}

static int tcpbench_send_rsp(NX_TCP_SOCKET *sock, uint32_t status,
                             uint32_t bytes, uint32_t elapsed_ms)
{
  uint8_t rsp[TCPBENCH_RSP_LEN];

  tcp_put_u32(rsp + 0, APP_TCPBENCH_RSP_MAGIC);
  tcp_put_u32(rsp + 4, status);
  tcp_put_u32(rsp + 8, bytes);
  tcp_put_u32(rsp + 12, elapsed_ms);
  return app_net_tcp_send(sock, rsp, TCPBENCH_RSP_LEN, 20);
}

static int tcpbench_sink(NX_TCP_SOCKET *sock, uint32_t length, uint32_t *elapsed_ms)
{
  uint32_t total = 0U;
  uint32_t t0 = HAL_GetTick();
  uint32_t last_progress = t0;

  while (total < length)
  {
    NX_PACKET *pkt = NX_NULL;
    uint32_t now;

    app_hb_mark(APP_HB_TCP);
    if (nx_tcp_socket_receive(sock, &pkt, 10) == NX_SUCCESS)
    {
      ULONG len = pkt->nx_packet_length;
      uint32_t left = length - total;

      nx_packet_release(pkt);
      total += ((uint32_t)len > left) ? left : (uint32_t)len;
      last_progress = HAL_GetTick();
      continue;
    }

    now = HAL_GetTick();
    if (((now - last_progress) >= TCPBENCH_IO_STALL_MS) ||
        ((now - t0) >= TCPBENCH_IO_TIMEOUT))
    {
      *elapsed_ms = now - t0;
      return -1;
    }
  }
  *elapsed_ms = HAL_GetTick() - t0;
  return 0;
}

static int tcpbench_source(NX_TCP_SOCKET *sock, uint32_t length, uint32_t *elapsed_ms)
{
  uint32_t sent = 0U;
  uint32_t t0 = HAL_GetTick();
  uint32_t last_progress = t0;

  tcpbench_fill_pattern();
  while (sent < length)
  {
    uint32_t n = length - sent;
    uint32_t now;
    int rc;

    app_hb_mark(APP_HB_TCP);
    if (n > APP_TCPBENCH_CHUNK)
    {
      n = APP_TCPBENCH_CHUNK;
    }
    /* Pace against the MAC TX ring before queueing the next segment.  The
       IP thread (priority 9) preempts this thread when TX-complete frees a
       descriptor, so a spin here cannot starve the cleanup path. */
    {
      uint32_t spin = 0U;

      while (app_eth_tx_buffers_in_use() >= TCPBENCH_TX_IN_USE_MAX)
      {
        if ((++spin & 0x3FFU) == 0U)
        {
          app_hb_mark(APP_HB_TCP);
        }
        now = HAL_GetTick();
        if (((now - last_progress) >= TCPBENCH_IO_STALL_MS) ||
            ((now - t0) >= TCPBENCH_IO_TIMEOUT))
        {
          tcpbench_last_status = 1U;
          *elapsed_ms = now - t0;
          return -1;
        }
      }
    }

    rc = app_net_tcp_send(sock, tcpbench_tx_buf, n, 10);
    if (rc == 0)
    {
      sent += n;
      last_progress = HAL_GetTick();
    }
    else
    {
      now = HAL_GetTick();
      if ((rc == (int)NX_NOT_CONNECTED) ||
          ((now - last_progress) >= TCPBENCH_IO_STALL_MS) ||
          ((now - t0) >= TCPBENCH_IO_TIMEOUT))
      {
        tcpbench_last_status = (uint32_t)rc;
        *elapsed_ms = now - t0;
        return -1;
      }
      tx_thread_sleep(1);
    }
  }
  *elapsed_ms = HAL_GetTick() - t0;
  return 0;
}

static void tcpbench_serve_one(NX_TCP_SOCKET *sock)
{
  uint8_t req[TCPBENCH_REQ_LEN];
  uint32_t magic;
  uint32_t op;
  uint32_t length;
  uint32_t elapsed = 0U;
  int ok = -1;

  if (tcpbench_recv_exact(sock, req, TCPBENCH_REQ_LEN, 5000U) != 0)
  {
    tcpbench_errors++;
    return;
  }

  magic  = tcp_get_u32(req + 0);
  op     = tcp_get_u32(req + 4);
  length = tcp_get_u32(req + 8);
  if ((magic != APP_TCPBENCH_REQ_MAGIC) ||
      ((op != APP_TCPBENCH_OP_SINK) && (op != APP_TCPBENCH_OP_SOURCE)))
  {
    tcpbench_errors++;
    tcpbench_last_status = 1U;
    (void)tcpbench_send_rsp(sock, 1U, 0U, 0U);
    return;
  }

  if (tcpbench_send_rsp(sock, 0U, 0U, 0U) != 0)
  {
    tcpbench_errors++;
    return;
  }

  if (op == APP_TCPBENCH_OP_SINK)
  {
    ok = tcpbench_sink(sock, length, &elapsed);
    tcpbench_sink_runs++;
    con_printf("tcp: sink %lu bytes in %lu ms (status=%d)\r\n",
               (unsigned long)length, (unsigned long)elapsed, ok);
  }
  else
  {
    ok = tcpbench_source(sock, length, &elapsed);
    tcpbench_source_runs++;
    con_printf("tcp: source %lu bytes in %lu ms (status=%d)\r\n",
               (unsigned long)length, (unsigned long)elapsed, ok);
  }

  (void)tcpbench_send_rsp(sock, (ok == 0) ? 0U : 2U, length, elapsed);
  if (ok == 0)
  {
    tcpbench_last_bytes = length;
    tcpbench_last_ms = elapsed;
  }
  else
  {
    tcpbench_errors++;
  }
}

void app_tcpbench_thread_entry(ULONG input)
{
  NX_IP *ip;
  UINT   status;

  (void)input;

  while (net_dbg_up == 0U)
  {
    app_hb_mark(APP_HB_TCP);
    tx_thread_sleep(10);
  }

  ip = app_net_ip_instance();
  status = nx_tcp_socket_create(ip, &tcpbench_socket, "tcpbench", NX_IP_NORMAL,
                                NX_FRAGMENT_OKAY, NX_IP_TIME_TO_LIVE,
                                TCPBENCH_WINDOW, NX_NULL, NX_NULL);
  if (status == NX_SUCCESS)
  {
    status = nx_tcp_server_socket_listen(ip, APP_TCPBENCH_PORT, &tcpbench_socket,
                                         2U, NX_NULL);
  }
  if (status != NX_SUCCESS)
  {
    tcpbench_last_status = (uint32_t)status;
    tcpbench_errors++;
    con_printf("tcp: listen setup failed status=0x%lx\r\n", (unsigned long)status);
    for (;;)
    {
      app_hb_mark(APP_HB_TCP);
      tx_thread_sleep(10);
    }
  }

  tcpbench_listening = 1U;
  con_printf("tcp: throughput server on port %u (window=%u, chunk=%u)\r\n",
             (unsigned)APP_TCPBENCH_PORT, (unsigned)TCPBENCH_WINDOW,
             (unsigned)APP_TCPBENCH_CHUNK);

  for (;;)
  {
    app_hb_mark(APP_HB_TCP);
    status = nx_tcp_server_socket_accept(&tcpbench_socket, 10);
    if (status != NX_SUCCESS)
    {
      tx_thread_sleep(1);
      continue;
    }

    tcpbench_connections++;
    tcpbench_serve_one(&tcpbench_socket);

    (void)nx_tcp_socket_disconnect(&tcpbench_socket, 100);
    (void)nx_tcp_server_socket_unaccept(&tcpbench_socket);
    status = nx_tcp_server_socket_relisten(ip, APP_TCPBENCH_PORT, &tcpbench_socket);
    if (status != NX_SUCCESS)
    {
      tcpbench_last_status = (uint32_t)status;
      tcpbench_errors++;
      con_printf("tcp: relisten failed status=0x%lx\r\n", (unsigned long)status);
      tx_thread_sleep(10);
    }
  }
}

void app_tcpbench_get_stats(app_tcpbench_stats_t *out)
{
  out->listening     = tcpbench_listening;
  out->port          = APP_TCPBENCH_PORT;
  out->connections   = tcpbench_connections;
  out->sink_runs     = tcpbench_sink_runs;
  out->source_runs   = tcpbench_source_runs;
  out->last_bytes    = tcpbench_last_bytes;
  out->last_ms       = tcpbench_last_ms;
  out->errors        = tcpbench_errors;
  out->last_status   = tcpbench_last_status;
}
