/**
  ******************************************************************************
  * @file    Core/Src/app_telem.c
  * @brief   UDP sender: drains the acquisition window ring into TEL1 datagrams.
  *
  *   One window (500 frames x 4 channels) becomes three datagrams of
  *   170 + 170 + 160 frames, each carrying seq/window/chunk and a CRC32. The
  *   sender thread reads the window straight out of the ring (app_acq.c) and
  *   hands each datagram to NetXDuo; the copy into the NX_PACKET happens in
  *   the stack, the ring itself never moves data twice.
  ******************************************************************************
  */

#include "app_telem.h"
#include "app_acq.h"
#include "app_config.h"
#include "app_net.h"
#include "app_stacks.h"
#include "main.h"

#include "tx_api.h"
#include "nx_api.h"

#include <string.h>

#define TELEM_STACK_SIZE  3072U
#define TELEM_PRIORITY    6U

static TX_THREAD     telem_thread;
static uint8_t       telem_stack[TELEM_STACK_SIZE];
static NX_UDP_SOCKET telem_socket;

static uint8_t telem_tx_buf[APP_TELEM_HDR_BYTES +
                            (APP_TELEM_CHUNK_FRAMES * APP_ACQ_CH_MAX * 2U) +
                            APP_TELEM_CRC_BYTES];

static uint32_t telem_dest_ip   = APP_TELEM_DEST_IP;
static uint32_t telem_dest_port = APP_TELEM_DEST_PORT;
static volatile uint32_t telem_running;
static volatile uint32_t telem_socket_up;
static uint32_t telem_seq;
static uint32_t telem_windows;
static uint32_t telem_chunks;
static uint32_t telem_bytes;
static uint32_t telem_errors;
static uint32_t telem_last_status;

static void telem_send_window(const app_acq_window_t *w);

void app_telem_thread_init(void)
{
  app_stacks_bind(APP_STK_TELEM, telem_stack, TELEM_STACK_SIZE);
  if (tx_thread_create(&telem_thread, "telem", app_telem_thread_entry, 0,
                       telem_stack, TELEM_STACK_SIZE, TELEM_PRIORITY, TELEM_PRIORITY,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
}

static void telem_put_u16(uint8_t *p, uint16_t v)
{
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)(v >> 8);
}

static void telem_put_u32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)((v >> 8) & 0xFFU);
  p[2] = (uint8_t)((v >> 16) & 0xFFU);
  p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* IEEE 802.3 CRC-32 with a 16-entry nibble table: 1 KB/s of frames costs
   nothing, 80 KB/s costs about 1 percent of one core. */
static const uint32_t telem_crc32_nibble[16] = {
    0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL,
    0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
    0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL,
    0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL,
};

static uint32_t telem_crc32(const uint8_t *p, uint32_t len)
{
  uint32_t crc = 0xFFFFFFFFUL;

  for (uint32_t i = 0U; i < len; i++)
  {
    crc ^= p[i];
    crc = (crc >> 4) ^ telem_crc32_nibble[crc & 0x0FU];
    crc = (crc >> 4) ^ telem_crc32_nibble[crc & 0x0FU];
  }
  return crc ^ 0xFFFFFFFFUL;
}

static void telem_send_window(const app_acq_window_t *w)
{
  uint32_t done = 0U;
  uint32_t total = w->frames;
  uint16_t chunk = 0U;
  uint16_t chunks = (uint16_t)((total + APP_TELEM_CHUNK_FRAMES - 1U) / APP_TELEM_CHUNK_FRAMES);

  while (done < total)
  {
    uint32_t n = total - done;
    uint32_t payload;
    uint32_t len;
    uint32_t crc;
    uint8_t *p = telem_tx_buf;
    int rc;

    if (n > APP_TELEM_CHUNK_FRAMES)
    {
      n = APP_TELEM_CHUNK_FRAMES;
    }
    payload = n * (uint32_t)w->channels * 2U;

    telem_put_u32(p + 0, APP_TELEM_MAGIC);
    p[4] = APP_TELEM_VERSION;
    p[5] = (uint8_t)w->channels;
    telem_put_u16(p + 6, (uint16_t)n);
    telem_put_u32(p + 8, telem_seq);
    telem_put_u32(p + 12, w->index);
    telem_put_u32(p + 16, w->t_ms);
    telem_put_u32(p + 20, w->epoch);
    telem_put_u16(p + 24, w->frames);
    telem_put_u16(p + 26, chunk);
    telem_put_u16(p + 28, chunks);
    telem_put_u16(p + 30, 0U);

    memcpy(p + APP_TELEM_HDR_BYTES, &w->samples[done * w->channels], payload);
    crc = telem_crc32(p, APP_TELEM_HDR_BYTES + payload);
    telem_put_u32(p + APP_TELEM_HDR_BYTES + payload, crc);

    len = APP_TELEM_HDR_BYTES + payload + APP_TELEM_CRC_BYTES;
    rc = app_net_udp_send(&telem_socket, p, len, telem_dest_ip, telem_dest_port);
    telem_seq++;
    if (rc == 0)
    {
      telem_chunks++;
      telem_bytes += len;
    }
    else
    {
      telem_errors++;
      telem_last_status = (uint32_t)rc;
    }

    done += n;
    chunk++;
  }

  telem_windows++;
}

void app_telem_thread_entry(ULONG input)
{
  NX_IP *ip;
  UINT   status;

  (void)input;

  /* The IP instance only exists once the net thread's nx_ip_create() is done. */
  while (net_dbg_up == 0U)
  {
    tx_thread_sleep(10);
  }

  ip = app_net_ip_instance();
  status = nx_udp_socket_create(ip, &telem_socket, "telem", NX_IP_NORMAL,
                                NX_FRAGMENT_OKAY, NX_IP_TIME_TO_LIVE, 16U);
  if (status == NX_SUCCESS)
  {
    status = nx_udp_socket_bind(&telem_socket, APP_TELEM_LOCAL_PORT, NX_WAIT_FOREVER);
  }

  if (status != NX_SUCCESS)
  {
    telem_last_status = (uint32_t)status;
    telem_errors++;
    con_printf("telem: socket setup failed status=0x%lx\r\n", (unsigned long)status);
  }
  else
  {
    telem_socket_up = 1U;
    con_printf("telem: socket up, local port %lu\r\n",
               (unsigned long)APP_TELEM_LOCAL_PORT);
  }

  for (;;)
  {
    const app_acq_window_t *w = app_acq_window_peek();

    if (w == NULL)
    {
      tx_thread_sleep(1);
      continue;
    }

    if ((telem_running != 0U) && (telem_socket_up != 0U))
    {
      telem_send_window(w);
    }
    /* else: streaming is off, drop the window so the ring never backs up */
    app_acq_window_release();
  }
}

void app_telem_start(void)
{
  telem_running = 1U;
  app_acq_window_wanted = 1U;
}

void app_telem_stop(void)
{
  telem_running = 0U;
  app_acq_window_wanted = 0U;
}

int app_telem_running(void)
{
  return (telem_running != 0U) ? 1 : 0;
}

void app_telem_set_dest(uint32_t ip, uint32_t port)
{
  telem_dest_ip = ip;
  telem_dest_port = port;
}

void app_telem_get_stats(app_telem_stats_t *out)
{
  out->running     = telem_running;
  out->socket_up   = telem_socket_up;
  out->dest_ip     = telem_dest_ip;
  out->dest_port   = telem_dest_port;
  out->windows     = telem_windows;
  out->chunks      = telem_chunks;
  out->bytes       = telem_bytes;
  out->errors      = telem_errors;
  out->last_status = telem_last_status;
  out->seq         = telem_seq;
}
