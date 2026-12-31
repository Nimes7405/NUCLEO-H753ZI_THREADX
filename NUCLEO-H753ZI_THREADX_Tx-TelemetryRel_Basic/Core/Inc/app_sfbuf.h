#ifndef APP_SFBUF_H
#define APP_SFBUF_H

#include <stdint.h>
#include "app_acq.h"

/*
 * Store-and-forward buffer on the microSD card.
 *
 * Every buffered window is one fixed 4096-byte record:
 *
 *   offset  size  field
 *   0       4     magic      0x31464253 ("SBF1")
 *   4       1     version    1
 *   5       1     channels   4
 *   6       2     frames     500
 *   8       4     index      acquisition window index
 *   12      4     t_ms       uptime ms when the window closed
 *   16      4     epoch      RTC Unix seconds (0 when unset)
 *   20      4     flags      0
 *   24      4     crc32      IEEE CRC-32 over header bytes 0..23 + samples
 *   28      4     reserved   0
 *   32      4000  samples    frames x channels x uint16, frame-major
 *   4032    64    padding    zeros (record = 8 SD sectors)
 *
 * Records are appended to SFBnnnnn.BIN (FAT 8.3). Files rotate at 4 MB
 * (1024 records, ~51 s of capture); the oldest file is deleted once every
 * record in it has been forwarded.
 */

#define APP_SFBUF_RECORD_BYTES     4096U
#define APP_SFBUF_FILE_MAX_BYTES   (4UL * 1024UL * 1024UL)

typedef struct
{
  uint32_t index;
  uint32_t t_ms;
  uint32_t epoch;
  uint16_t frames;
  uint16_t channels;
  const uint16_t *samples;   /* points into the buffer module's record buffer */
} app_sfbuf_rec_t;

typedef struct
{
  uint32_t mounted;
  uint32_t ready;
  uint32_t head_file;
  uint32_t tail_file;
  uint32_t records_pending;
  uint32_t records_stored;
  uint32_t records_forwarded;
  uint32_t records_bad;
  uint32_t errors;
  uint32_t bytes_stored;
  uint32_t bytes_forwarded;
} app_sfbuf_stats_t;

/* ThreadX mutex, from tx_application_define(). */
void app_sfbuf_thread_init(void);

/* Re-scan the card after a successful mount; called by the storage thread
   and by `sd mount`/`sd format`. */
void app_sfbuf_on_mount(void);

/* 1 while at least one buffered record is waiting. */
int app_sfbuf_pending(void);

/* Append a live window.  0 on success, negative when the card is not usable
   or the write failed (the caller then drops the window). */
int app_sfbuf_write_window(const app_acq_window_t *w);

/* Peek the oldest valid record: 1 returned, 0 nothing pending, <0 I/O error.
   The record stays pending until app_sfbuf_release_oldest(1). */
int app_sfbuf_peek_oldest(app_sfbuf_rec_t *rec);
void app_sfbuf_release_oldest(int sent_ok);

/* Delete every buffered file (console `sf clear`). */
int app_sfbuf_clear(void);

void app_sfbuf_get_stats(app_sfbuf_stats_t *out);

#endif
