/**
  ******************************************************************************
  * @file    Core/Src/app_sfbuf.c
  * @brief   Store-and-forward buffer on the SPI microSD card (FileX).
  *
  *   The telem thread appends raw acquisition windows when the link is down
  *   (or when a backlog is already draining), then replays the oldest records
  *   in order once the link returns.  File contents are immutable once
  *   written except for the growing tail file, which is only read up to the
  *   size recorded by its own writer.
  ******************************************************************************
  */

#include "app_sfbuf.h"
#include "app_config.h"
#include "app_console.h"
#include "app_fxsd.h"

#include "tx_api.h"

#include <stdio.h>
#include <string.h>

#define SFB_MAGIC          0x31464253UL   /* "SBF1" */
#define SFB_VERSION        1U
#define SFB_HDR_BYTES      32U
#define SFB_FILE_NAME_LEN  16U

typedef struct
{
  int found;
  uint32_t min_idx;
  uint32_t max_idx;
  uint32_t min_size;
  uint32_t max_size;
  uint32_t total_records;
  uint32_t count;
} sfbuf_scan_ctx_t;

static TX_MUTEX sfbuf_mutex;
static uint32_t sfbuf_mutex_ready;
static uint32_t sfbuf_ready;

static uint32_t sfbuf_head_idx;
static uint32_t sfbuf_tail_idx;
static uint32_t sfbuf_head_off;
static uint32_t sfbuf_head_size;
static uint32_t sfbuf_tail_size;
static uint32_t sfbuf_tail_exists;
static uint32_t sfbuf_wr_open;
static uint32_t sfbuf_rd_open;
static uint32_t sfbuf_rd_idx;
static uint32_t sfbuf_rd_pos;

static uint32_t sfbuf_pending_count;
static uint32_t sfbuf_stored_count;
static uint32_t sfbuf_forwarded_count;
static uint32_t sfbuf_bad_count;
static uint32_t sfbuf_error_count;
static uint32_t sfbuf_bytes_stored;
static uint32_t sfbuf_bytes_forwarded;

static uint8_t sfbuf_buf[APP_SFBUF_RECORD_BYTES]
    __attribute__((section(".telemetry"), aligned(32)));

static int sfbuf_lock(void)
{
  if (sfbuf_mutex_ready == 0U)
  {
    return -1;
  }
  return (tx_mutex_get(&sfbuf_mutex, TX_WAIT_FOREVER) == TX_SUCCESS) ? 0 : -1;
}

static void sfbuf_unlock(void)
{
  if (sfbuf_mutex_ready != 0U)
  {
    (void)tx_mutex_put(&sfbuf_mutex);
  }
}

void app_sfbuf_thread_init(void)
{
  if (tx_mutex_create(&sfbuf_mutex, "sfbuf", TX_INHERIT) == TX_SUCCESS)
  {
    sfbuf_mutex_ready = 1U;
  }
}

static void sfbuf_put_u16(uint8_t *p, uint16_t v)
{
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)(v >> 8);
}

static void sfbuf_put_u32(uint8_t *p, uint32_t v)
{
  p[0] = (uint8_t)(v & 0xFFU);
  p[1] = (uint8_t)((v >> 8) & 0xFFU);
  p[2] = (uint8_t)((v >> 16) & 0xFFU);
  p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint16_t sfbuf_get_u16(const uint8_t *p)
{
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t sfbuf_get_u32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const uint32_t sfbuf_crc_nibble[16] = {
    0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL,
    0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
    0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL,
    0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL,
};

static uint32_t sfbuf_crc32_update(uint32_t crc, const uint8_t *p, uint32_t len)
{
  for (uint32_t i = 0U; i < len; i++)
  {
    crc ^= p[i];
    crc = (crc >> 4) ^ sfbuf_crc_nibble[crc & 0x0FU];
    crc = (crc >> 4) ^ sfbuf_crc_nibble[crc & 0x0FU];
  }
  return crc;
}

static uint32_t sfbuf_record_crc(const uint8_t *rec, uint32_t sample_bytes)
{
  uint32_t crc = 0xFFFFFFFFUL;

  crc = sfbuf_crc32_update(crc, rec, 24U);
  crc = sfbuf_crc32_update(crc, rec + SFB_HDR_BYTES, sample_bytes);
  return crc ^ 0xFFFFFFFFUL;
}

static void sfbuf_file_name(uint32_t idx, char *out, uint32_t size)
{
  (void)snprintf(out, size, "SFB%05lu.BIN", (unsigned long)idx);
}

/* "SFBnnnnn.BIN", case-insensitive, exactly 12 characters. */
static int sfbuf_name_index(const char *name, uint32_t *idx)
{
  static const char prefix[3] = {'S', 'F', 'B'};
  static const char suffix[3] = {'B', 'I', 'N'};
  uint32_t v = 0U;

  if ((name == NULL) || (strlen(name) != 12U))
  {
    return -1;
  }
  for (uint32_t i = 0U; i < 3U; i++)
  {
    char c = name[i];
    if ((c >= 'a') && (c <= 'z')) { c = (char)(c - 'a' + 'A'); }
    if (c != prefix[i])
    {
      return -1;
    }
  }
  for (uint32_t i = 3U; i < 8U; i++)
  {
    char c = name[i];
    if ((c < '0') || (c > '9'))
    {
      return -1;
    }
    v = (v * 10U) + (uint32_t)(c - '0');
  }
  if (name[8] != '.')
  {
    return -1;
  }
  for (uint32_t i = 0U; i < 3U; i++)
  {
    char c = name[9U + i];
    if ((c >= 'a') && (c <= 'z')) { c = (char)(c - 'a' + 'A'); }
    if (c != suffix[i])
    {
      return -1;
    }
  }
  *idx = v;
  return 0;
}

static int sfbuf_scan_entry(const char *name, uint32_t size, void *ctx)
{
  sfbuf_scan_ctx_t *sc = (sfbuf_scan_ctx_t *)ctx;
  uint32_t idx = 0U;

  if (sfbuf_name_index(name, &idx) != 0)
  {
    return 0;
  }
  sc->count++;
  sc->total_records += (size / APP_SFBUF_RECORD_BYTES);
  if ((sc->found == 0) || (idx < sc->min_idx))
  {
    sc->min_idx = idx;
    sc->min_size = size;
  }
  if ((sc->found == 0) || (idx > sc->max_idx))
  {
    sc->max_idx = idx;
    sc->max_size = size;
  }
  sc->found = 1;
  return 0;
}

static void sfbuf_close_handles_locked(void)
{
  if (sfbuf_wr_open != 0U)
  {
    (void)app_fxsd_wr_close();
    sfbuf_wr_open = 0U;
  }
  if (sfbuf_rd_open != 0U)
  {
    (void)app_fxsd_rd_close();
    sfbuf_rd_open = 0U;
  }
  sfbuf_rd_idx = 0U;
  sfbuf_rd_pos = 0U;
}

static void sfbuf_scan_locked(void)
{
  sfbuf_scan_ctx_t sc;

  memset(&sc, 0, sizeof(sc));
  sfbuf_head_idx = 0U;
  sfbuf_tail_idx = 0U;
  sfbuf_head_off = 0U;
  sfbuf_head_size = 0U;
  sfbuf_tail_size = 0U;
  sfbuf_tail_exists = 0U;
  sfbuf_pending_count = 0U;

  if (app_fxsd_dir_scan(sfbuf_scan_entry, &sc) < 0)
  {
    sfbuf_error_count++;
    return;
  }
  if (sc.found == 0)
  {
    return;
  }

  sfbuf_head_idx = sc.min_idx;
  sfbuf_tail_idx = sc.max_idx;
  sfbuf_head_off = 0U;
  sfbuf_head_size = sc.min_size;
  if ((sc.max_size % APP_SFBUF_RECORD_BYTES) != 0U)
  {
    /* A power loss left a partial tail record: keep the complete records in
       that file for replay, but start the next append in a fresh file so no
       record ever lands on a non-4 KiB boundary. */
    sfbuf_tail_idx++;
    sfbuf_tail_size = 0U;
    sfbuf_tail_exists = 0U;
  }
  else
  {
    sfbuf_tail_size = sc.max_size;
    sfbuf_tail_exists = 1U;
  }
  sfbuf_pending_count = sc.total_records;
}

static void sfbuf_purge_locked(void)
{
  uint32_t idx = sfbuf_head_idx;
  char name[SFB_FILE_NAME_LEN];

  sfbuf_close_handles_locked();
  for (;;)
  {
    sfbuf_file_name(idx, name, sizeof(name));
    (void)app_fxsd_delete(name);
    if (idx >= sfbuf_tail_idx)
    {
      break;
    }
    idx++;
  }
  sfbuf_head_idx = sfbuf_tail_idx;
  sfbuf_head_off = 0U;
  sfbuf_head_size = 0U;
  sfbuf_tail_size = 0U;
  sfbuf_tail_exists = 0U;
  sfbuf_pending_count = 0U;
}

static int sfbuf_head_file_size_locked(void)
{
  return (sfbuf_head_idx == sfbuf_tail_idx) ? (int)sfbuf_tail_size
                                            : (int)sfbuf_head_size;
}

static void sfbuf_advance_head_locked(void)
{
  char name[SFB_FILE_NAME_LEN];

  if (sfbuf_rd_open != 0U)
  {
    (void)app_fxsd_rd_close();
    sfbuf_rd_open = 0U;
    sfbuf_rd_pos = 0U;
  }
  sfbuf_file_name(sfbuf_head_idx, name, sizeof(name));
  (void)app_fxsd_delete(name);

  if (sfbuf_head_idx < sfbuf_tail_idx)
  {
    sfbuf_head_idx++;
    sfbuf_head_off = 0U;
    if (sfbuf_head_idx == sfbuf_tail_idx)
    {
      sfbuf_head_size = sfbuf_tail_size;
    }
    else
    {
      sfbuf_file_name(sfbuf_head_idx, name, sizeof(name));
      if (app_fxsd_file_size(name, &sfbuf_head_size) != 0)
      {
        sfbuf_head_size = 0U;
      }
    }
  }
  else
  {
    /* The only file was consumed; leave the indices where they are and let
       the next write recreate it. */
    sfbuf_head_off = 0U;
    sfbuf_head_size = 0U;
    sfbuf_tail_size = 0U;
    sfbuf_tail_exists = 0U;
  }
}

void app_sfbuf_on_mount(void)
{
  if (sfbuf_lock() != 0)
  {
    return;
  }
  if (sfbuf_ready != 0U)
  {
    sfbuf_close_handles_locked();
  }
  sfbuf_ready = 1U;
  sfbuf_scan_locked();
  sfbuf_unlock();
}

int app_sfbuf_pending(void)
{
  int pending;

  if (sfbuf_lock() != 0)
  {
    return 0;
  }
  pending = (sfbuf_ready != 0U) && (sfbuf_pending_count != 0U);
  sfbuf_unlock();
  return pending;
}

int app_sfbuf_write_window(const app_acq_window_t *w)
{
  uint32_t sample_bytes;
  uint32_t crc;
  char name[SFB_FILE_NAME_LEN];
  int rc;

  if ((w == NULL) || (w->frames == 0U) || (w->frames > APP_ACQ_WINDOW_FRAMES) ||
      (w->channels == 0U) || (w->channels > APP_ACQ_CH_MAX))
  {
    return -1;
  }
  sample_bytes = (uint32_t)w->frames * (uint32_t)w->channels * 2U;
  if ((SFB_HDR_BYTES + sample_bytes) > APP_SFBUF_RECORD_BYTES)
  {
    return -1;
  }

  if (sfbuf_lock() != 0)
  {
    return -1;
  }
  if ((sfbuf_ready == 0U) || (app_fxsd_is_mounted() == 0))
  {
    sfbuf_unlock();
    return -1;
  }

  if ((sfbuf_tail_exists != 0U) &&
      ((sfbuf_tail_size + APP_SFBUF_RECORD_BYTES) > APP_SFBUF_FILE_MAX_BYTES))
  {
    if (sfbuf_head_idx == sfbuf_tail_idx)
    {
      sfbuf_head_size = sfbuf_tail_size;
    }
    if (sfbuf_tail_idx >= 99999U)
    {
      sfbuf_error_count++;
      sfbuf_unlock();
      return -2;
    }
    if (sfbuf_wr_open != 0U)
    {
      (void)app_fxsd_wr_close();
      sfbuf_wr_open = 0U;
    }
    sfbuf_tail_idx++;
    sfbuf_tail_size = 0U;
    sfbuf_tail_exists = 0U;
  }

  memset(sfbuf_buf, 0, APP_SFBUF_RECORD_BYTES);
  sfbuf_put_u32(sfbuf_buf + 0, SFB_MAGIC);
  sfbuf_buf[4] = SFB_VERSION;
  sfbuf_buf[5] = (uint8_t)w->channels;
  sfbuf_put_u16(sfbuf_buf + 6, w->frames);
  sfbuf_put_u32(sfbuf_buf + 8, w->index);
  sfbuf_put_u32(sfbuf_buf + 12, w->t_ms);
  sfbuf_put_u32(sfbuf_buf + 16, w->epoch);
  sfbuf_put_u32(sfbuf_buf + 20, 0U);
  memcpy(sfbuf_buf + SFB_HDR_BYTES, w->samples, sample_bytes);
  crc = sfbuf_record_crc(sfbuf_buf, sample_bytes);
  sfbuf_put_u32(sfbuf_buf + 24, crc);
  sfbuf_put_u32(sfbuf_buf + 28, 0U);

  sfbuf_file_name(sfbuf_tail_idx, name, sizeof(name));
  if (sfbuf_wr_open == 0U)
  {
    rc = app_fxsd_wr_open(name);
    if (rc != 0)
    {
      sfbuf_error_count++;
      sfbuf_unlock();
      return -3;
    }
    sfbuf_wr_open = 1U;
  }
  rc = app_fxsd_wr_write(sfbuf_buf, APP_SFBUF_RECORD_BYTES);
  if (rc != 0)
  {
    sfbuf_error_count++;
    (void)app_fxsd_wr_close();
    sfbuf_wr_open = 0U;
    sfbuf_unlock();
    return -3;
  }
  if (app_fxsd_wr_flush() != 0)
  {
    sfbuf_error_count++;
  }

  sfbuf_tail_exists = 1U;
  sfbuf_tail_size += APP_SFBUF_RECORD_BYTES;
  if (sfbuf_head_idx == sfbuf_tail_idx && sfbuf_pending_count == 0U)
  {
    sfbuf_head_size = sfbuf_tail_size;
  }
  sfbuf_pending_count++;
  sfbuf_stored_count++;
  sfbuf_bytes_stored += APP_SFBUF_RECORD_BYTES;
  sfbuf_unlock();
  return 0;
}

int app_sfbuf_peek_oldest(app_sfbuf_rec_t *rec)
{
  char name[SFB_FILE_NAME_LEN];
  int skips = 0;
  int read_retries = 0;

  if (rec == NULL)
  {
    return -1;
  }
  if (sfbuf_lock() != 0)
  {
    return -1;
  }
  if ((sfbuf_ready == 0U) || (sfbuf_pending_count == 0U))
  {
    sfbuf_unlock();
    return 0;
  }

  for (;;)
  {
    int head_size;
    uint32_t got = 0U;
    int rc;
    uint32_t sample_bytes;
    uint32_t crc_wire;
    uint32_t crc_calc;
    uint32_t idx;
    uint32_t t_ms;
    uint32_t epoch;
    uint16_t frames;
    uint8_t channels;

    head_size = sfbuf_head_file_size_locked();
    if ((sfbuf_head_off + APP_SFBUF_RECORD_BYTES) > (uint32_t)head_size)
    {
      if (sfbuf_head_idx == sfbuf_tail_idx)
      {
        /* Bookkeeping says there is data but the file has no complete record
           (e.g. a trailing partial write).  Treat the buffer as empty. */
        sfbuf_purge_locked();
        sfbuf_unlock();
        return 0;
      }
      sfbuf_advance_head_locked();
      read_retries = 0;
      if (sfbuf_pending_count == 0U)
      {
        sfbuf_purge_locked();
        sfbuf_unlock();
        return 0;
      }
      continue;
    }

    sfbuf_file_name(sfbuf_head_idx, name, sizeof(name));
    if ((sfbuf_rd_open == 0U) || (sfbuf_rd_idx != sfbuf_head_idx))
    {
      if (sfbuf_rd_open != 0U)
      {
        (void)app_fxsd_rd_close();
        sfbuf_rd_open = 0U;
      }
      if (app_fxsd_rd_open(name) != 0)
      {
        sfbuf_error_count++;
        sfbuf_unlock();
        return -1;
      }
      sfbuf_rd_open = 1U;
      sfbuf_rd_idx = sfbuf_head_idx;
      sfbuf_rd_pos = 0U;
    }
    if (sfbuf_rd_pos != sfbuf_head_off)
    {
      if (app_fxsd_rd_seek(sfbuf_head_off) != 0)
      {
        (void)app_fxsd_rd_close();
        sfbuf_rd_open = 0U;
        sfbuf_error_count++;
        sfbuf_unlock();
        return -1;
      }
      sfbuf_rd_pos = sfbuf_head_off;
    }

    rc = app_fxsd_rd_read(sfbuf_buf, APP_SFBUF_RECORD_BYTES, &got);
    if ((rc != 0) || (got != APP_SFBUF_RECORD_BYTES))
    {
      /* The reader's cached file size is from open time; the writer may have
         appended while head == tail.  Reopen once to refresh the size. */
      (void)app_fxsd_rd_close();
      sfbuf_rd_open = 0U;
      if (++read_retries <= 2)
      {
        continue;
      }
      sfbuf_error_count++;
      sfbuf_unlock();
      return -1;
    }
    sfbuf_rd_pos = sfbuf_head_off + APP_SFBUF_RECORD_BYTES;

    frames = sfbuf_get_u16(sfbuf_buf + 6);
    channels = sfbuf_buf[5];
    if ((sfbuf_get_u32(sfbuf_buf + 0) != SFB_MAGIC) ||
        (sfbuf_buf[4] != SFB_VERSION) ||
        (frames == 0U) || (frames > APP_ACQ_WINDOW_FRAMES) ||
        (channels == 0U) || (channels > APP_ACQ_CH_MAX))
    {
      crc_calc = 0U;
    }
    else
    {
      sample_bytes = (uint32_t)frames * (uint32_t)channels * 2U;
      if ((SFB_HDR_BYTES + sample_bytes) > APP_SFBUF_RECORD_BYTES)
      {
        crc_calc = 0U;
      }
      else
      {
        crc_wire = sfbuf_get_u32(sfbuf_buf + 24);
        crc_calc = sfbuf_record_crc(sfbuf_buf, sample_bytes);
        if (crc_wire != crc_calc)
        {
          crc_calc = 0U;
        }
        else
        {
          crc_calc = 1U;
        }
      }
    }

    if (crc_calc == 0U)
    {
      /* Corrupt record: skip it and keep looking, but do not loop forever. */
      sfbuf_bad_count++;
      sfbuf_head_off += APP_SFBUF_RECORD_BYTES;
      if (sfbuf_pending_count > 0U)
      {
        sfbuf_pending_count--;
      }
      if (sfbuf_pending_count == 0U)
      {
        sfbuf_purge_locked();
        sfbuf_unlock();
        return 0;
      }
      if (++skips >= 64)
      {
        sfbuf_unlock();
        return 0;
      }
      read_retries = 0;
      continue;
    }

    idx = sfbuf_get_u32(sfbuf_buf + 8);
    t_ms = sfbuf_get_u32(sfbuf_buf + 12);
    epoch = sfbuf_get_u32(sfbuf_buf + 16);
    rec->index = idx;
    rec->t_ms = t_ms;
    rec->epoch = epoch;
    rec->frames = frames;
    rec->channels = channels;
    rec->samples = (const uint16_t *)(const void *)(sfbuf_buf + SFB_HDR_BYTES);
    sfbuf_unlock();
    return 1;
  }
}

void app_sfbuf_release_oldest(int sent_ok)
{
  if (sent_ok == 0)
  {
    return;
  }
  if (sfbuf_lock() != 0)
  {
    return;
  }
  if (sfbuf_pending_count == 0U)
  {
    sfbuf_unlock();
    return;
  }

  sfbuf_head_off += APP_SFBUF_RECORD_BYTES;
  sfbuf_pending_count--;
  sfbuf_forwarded_count++;
  sfbuf_bytes_forwarded += APP_SFBUF_RECORD_BYTES;

  if (sfbuf_pending_count == 0U)
  {
    sfbuf_purge_locked();
  }
  sfbuf_unlock();
}

int app_sfbuf_clear(void)
{
  if (sfbuf_lock() != 0)
  {
    return -1;
  }
  if ((sfbuf_ready == 0U) || (app_fxsd_is_mounted() == 0))
  {
    sfbuf_unlock();
    return -1;
  }
  sfbuf_purge_locked();
  sfbuf_unlock();
  return 0;
}

void app_sfbuf_get_stats(app_sfbuf_stats_t *out)
{
  if (out == NULL)
  {
    return;
  }
  if (sfbuf_lock() != 0)
  {
    memset(out, 0, sizeof(*out));
    return;
  }
  out->mounted = (uint32_t)(app_fxsd_is_mounted() != 0);
  out->ready = sfbuf_ready;
  out->head_file = sfbuf_head_idx;
  out->tail_file = sfbuf_tail_idx;
  out->records_pending = sfbuf_pending_count;
  out->records_stored = sfbuf_stored_count;
  out->records_forwarded = sfbuf_forwarded_count;
  out->records_bad = sfbuf_bad_count;
  out->errors = sfbuf_error_count;
  out->bytes_stored = sfbuf_bytes_stored;
  out->bytes_forwarded = sfbuf_bytes_forwarded;
  sfbuf_unlock();
}
