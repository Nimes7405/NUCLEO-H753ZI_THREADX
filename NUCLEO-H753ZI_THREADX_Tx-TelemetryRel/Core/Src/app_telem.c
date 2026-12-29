/**
  ******************************************************************************
  * @file    Core/Src/app_telem.c
  * @brief   UDP sender: live windows plus store-and-forward replay.
  *
  *   One window (500 frames x 4 channels) becomes three datagrams of
  *   170 + 170 + 160 frames, each carrying seq/window/chunk and a CRC32. The
  *   sender thread reads the window straight out of the ring (app_acq.c) and
  *   hands each datagram to NetXDuo.
  *
  *   Store-and-forward: when the Ethernet link is down the same window is
  *   appended to the microSD buffer instead of being dropped. When a backlog
  *   exists, new live windows keep joining the tail and the oldest buffered
  *   record is forwarded first, so the PC sees one continuous, ordered stream
  *   (seq never skips) once the link comes back.
  ******************************************************************************
  */

#include "app_telem.h"
#include "app_acq.h"
#include "app_config.h"
#include "app_eth.h"
#include "app_net.h"
#include "app_nvm.h"
#include "app_sfbuf.h"
#include "app_stacks.h"
#include "app_watchdog.h"
#include "main.h"

#include "tx_api.h"
#include "nx_api.h"

#include <string.h>

#define TELEM_STACK_SIZE  6144U
/* Below the NetXDuo IP thread (priority 9): the IP thread releases the MAC TX
   descriptors on transmit-complete, and at priority 6 the sender could fill
   the 8-descriptor ring during a backlog burst and silently drop frames. */
#define TELEM_PRIORITY    10U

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
static volatile uint32_t telem_buf_enable = 1U;
static volatile uint32_t telem_autostart = 0U;
static uint32_t telem_seq;
static uint32_t telem_windows;
static uint32_t telem_chunks;
static uint32_t telem_bytes;
static uint32_t telem_errors;
static uint32_t telem_last_status;
static uint32_t telem_buffered;
static uint32_t telem_replayed;
static uint32_t telem_buffer_drops;

static int telem_send_fields(uint32_t index, uint32_t t_ms, uint32_t epoch,
                             uint32_t frames, uint32_t channels,
                             const uint16_t *samples);

void app_telem_thread_init(void)
{
  app_nvm_params_t params;

  app_nvm_current(&params);
  if (params.dest_ip != 0U)
  {
    telem_dest_ip = params.dest_ip;
  }
  if (params.dest_port != 0U)
  {
    telem_dest_port = params.dest_port;
  }
  telem_buf_enable = ((params.flags & APP_NVM_FLAG_BUF_ENABLE) != 0U) ? 1U : 0U;
  telem_autostart = ((params.flags & APP_NVM_FLAG_AUTOSTART) != 0U) ? 1U : 0U;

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

/* Returns 0 only when every chunk of the window was handed to NetXDuo. */
static int telem_send_fields(uint32_t index, uint32_t t_ms, uint32_t epoch,
                             uint32_t frames, uint32_t channels,
                             const uint16_t *samples)
{
  uint32_t done = 0U;
  uint32_t total = frames;
  uint16_t chunk = 0U;
  uint16_t chunks = (uint16_t)((total + APP_TELEM_CHUNK_FRAMES - 1U) / APP_TELEM_CHUNK_FRAMES);
  int all_ok = 1;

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
    payload = n * channels * 2U;

    telem_put_u32(p + 0, APP_TELEM_MAGIC);
    p[4] = APP_TELEM_VERSION;
    p[5] = (uint8_t)channels;
    telem_put_u16(p + 6, (uint16_t)n);
    telem_put_u32(p + 8, telem_seq);
    telem_put_u32(p + 12, index);
    telem_put_u32(p + 16, t_ms);
    telem_put_u32(p + 20, epoch);
    telem_put_u16(p + 24, (uint16_t)frames);
    telem_put_u16(p + 26, chunk);
    telem_put_u16(p + 28, chunks);
    telem_put_u16(p + 30, 0U);

    memcpy(p + APP_TELEM_HDR_BYTES, &samples[done * channels], payload);
    crc = telem_crc32(p, APP_TELEM_HDR_BYTES + payload);
    telem_put_u32(p + APP_TELEM_HDR_BYTES + payload, crc);

    len = APP_TELEM_HDR_BYTES + payload + APP_TELEM_CRC_BYTES;
    rc = app_net_udp_send(&telem_socket, p, len, telem_dest_ip, telem_dest_port);
    if (rc == 0)
    {
      telem_seq++;
      telem_chunks++;
      telem_bytes += len;
    }
    else
    {
      telem_errors++;
      telem_last_status = (uint32_t)rc;
      all_ok = 0;
      break;
    }

    done += n;
    chunk++;
  }

  if (all_ok != 0)
  {
    telem_windows++;
    return 0;
  }
  return -1;
}

static int telem_send_window(const app_acq_window_t *w)
{
  return telem_send_fields(w->index, w->t_ms, w->epoch, w->frames,
                           w->channels, w->samples);
}

static int telem_send_record(const app_sfbuf_rec_t *rec)
{
  return telem_send_fields(rec->index, rec->t_ms, rec->epoch, rec->frames,
                           rec->channels, rec->samples);
}

void app_telem_thread_entry(ULONG input)
{
  NX_IP *ip;
  UINT   status;
  app_sfbuf_rec_t rec;
  int replay_ready = 0;
  uint32_t replay_ping_due = 0U;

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
    con_printf("telem: socket up, local port %lu, dest %lu.%lu.%lu.%lu:%lu buf=%s\r\n",
               (unsigned long)APP_TELEM_LOCAL_PORT,
               (unsigned long)((telem_dest_ip >> 24) & 0xFFU),
               (unsigned long)((telem_dest_ip >> 16) & 0xFFU),
               (unsigned long)((telem_dest_ip >> 8) & 0xFFU),
               (unsigned long)(telem_dest_ip & 0xFFU),
               (unsigned long)telem_dest_port,
               (telem_buf_enable != 0U) ? "on" : "off");
  }

  for (;;)
  {
    const app_acq_window_t *w;

    app_hb_mark(APP_HB_TELEM);
    w = app_acq_window_peek();

    if ((telem_running == 0U) || (telem_socket_up == 0U))
    {
      if (w != NULL)
      {
        app_acq_window_release();
      }
      tx_thread_sleep(1);
      continue;
    }

    if ((telem_buf_enable != 0U) && (app_sfbuf_pending() != 0))
    {
      /* Backlog: keep the stream ordered by appending every live window to
         the tail and forwarding the oldest record whenever the link is up.
         Drain the whole ring here: the burst below plus a 4 KiB SD append can
         take longer than 50 ms, and leaving ring windows behind would slowly
         fill the 16 slots while a large backlog drains. */
      while (w != NULL)
      {
        if (app_sfbuf_write_window(w) == 0)
        {
          telem_buffered++;
        }
        else
        {
          telem_buffer_drops++;
        }
        app_acq_window_release();
        w = app_acq_window_peek();
      }

      if ((app_net_link_up() == 0) || (app_eth_link_up() == 0))
      {
        replay_ready = 0;
        replay_ping_due = 0U;
      }
      else if (replay_ready == 0)
      {
        /* After a link transition the ARP entry is gone and the PC side may
           still be coming up; a burst before then is dropped by the IP layer
           (nx_ip_send_packets_dropped) while send() still returns success.
           Verify the path with one bounded ICMP ping before replaying. */
        uint32_t now = tx_time_get();

        if ((int32_t)(now - replay_ping_due) >= 0)
        {
          uint32_t rtt_us = 0U;
          uint32_t nx_status = 0U;

          if (app_net_ping(telem_dest_ip, 200U, &rtt_us, &nx_status) == 0)
          {
            replay_ready = 1;
            con_printf("telem: replay path ready (ping %lu us), draining buffer\r\n",
                       (unsigned long)rtt_us);
          }
          else
          {
            replay_ping_due = tx_time_get() + TX_TIMER_TICKS_PER_SECOND;
          }
        }
      }
      else
      {
        /* The MAC TX ring has 8 descriptors and NetXDuo releases them from
           the IP thread; this thread sits below it (priority 10), so a short
           burst is safe and drains the backlog faster than the 20 windows/s
           producer even while live windows keep joining the tail. */
        for (int burst = 0; burst < 4; burst++)
        {
          int peek = app_sfbuf_peek_oldest(&rec);

          if (peek != 1)
          {
            break;
          }
          if (telem_send_record(&rec) == 0)
          {
            app_sfbuf_release_oldest(1);
            telem_replayed++;
          }
          else
          {
            app_sfbuf_release_oldest(0);
            break;
          }
        }
      }
      tx_thread_sleep(1);
      continue;
    }

    if (w == NULL)
    {
      tx_thread_sleep(1);
      continue;
    }

    if ((app_net_link_up() != 0) && (app_eth_link_up() != 0))
    {
      if (telem_send_window(w) == 0)
      {
        app_acq_window_release();
      }
      else
      {
        /* Send failed: buffer this window whole and replay it later. */
        if ((telem_buf_enable != 0U) && (app_sfbuf_write_window(w) == 0))
        {
          telem_buffered++;
        }
        else
        {
          telem_buffer_drops++;
        }
        app_acq_window_release();
      }
    }
    else
    {
      if ((telem_buf_enable != 0U) && (app_sfbuf_write_window(w) == 0))
      {
        telem_buffered++;
      }
      else
      {
        telem_buffer_drops++;
      }
      app_acq_window_release();
    }
    /* Let the IP thread release MAC TX descriptors and the lower-priority
       monitor/console run between windows. */
    tx_thread_sleep(1);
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

void app_telem_set_buffer(int enable)
{
  telem_buf_enable = (enable != 0) ? 1U : 0U;
}

int app_telem_buffer_enabled(void)
{
  return (telem_buf_enable != 0U) ? 1 : 0;
}

void app_telem_set_autostart(int enable)
{
  telem_autostart = (enable != 0) ? 1U : 0U;
}

int app_telem_autostart_enabled(void)
{
  return (telem_autostart != 0U) ? 1 : 0;
}

void app_telem_get_stats(app_telem_stats_t *out)
{
  app_sfbuf_stats_t sf;

  app_sfbuf_get_stats(&sf);
  out->running          = telem_running;
  out->socket_up        = telem_socket_up;
  out->dest_ip          = telem_dest_ip;
  out->dest_port        = telem_dest_port;
  out->windows          = telem_windows;
  out->chunks           = telem_chunks;
  out->bytes            = telem_bytes;
  out->errors           = telem_errors;
  out->last_status      = telem_last_status;
  out->seq              = telem_seq;
  out->buffer_enabled   = telem_buf_enable;
  out->buffered         = telem_buffered;
  out->replayed         = telem_replayed;
  out->buffer_drops     = telem_buffer_drops;
  out->buffer_pending   = sf.records_pending;
}
