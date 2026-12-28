#ifndef APP_TELEM_H
#define APP_TELEM_H

#include <stdint.h>
#include "tx_api.h"

/*
 * UDP stream of acquisition windows (see the protocol table in README.md).
 *
 * Every datagram is little endian:
 *
 *   offset  size  field
 *   0       4     magic         0x314C4554 ("TEL1")
 *   4       1     version       1
 *   5       1     channels      4
 *   6       2     frames        frames carried by this datagram
 *   8       4     seq           datagram sequence, +1 per datagram
 *   12      4     window        window index since `acq start`
 *   16      4     t_ms          uptime ms when the window closed
 *   20      4     epoch         RTC seconds (0 in this stage: no RTC)
 *   24      2     window_frames frames in the whole window (500)
 *   26      2     chunk         this datagram's chunk index
 *   28      2     chunks        datagrams in this window
 *   30      2     flags         0
 *   32      ...   samples       frames x channels x uint16, frame-major
 *   end-4   4     crc32         IEEE CRC-32 (zlib.crc32) over header+samples
 *
 * A 500-frame window travels as 170 + 170 + 160 frames; each datagram stays
 * under the 1472-byte IP payload limit, so nothing is IP-fragmented.
 */

#define APP_TELEM_MAGIC      0x314C4554UL   /* "TEL1" */
#define APP_TELEM_VERSION    1U
#define APP_TELEM_HDR_BYTES  32U
#define APP_TELEM_CRC_BYTES  4U

typedef struct
{
  uint32_t running;
  uint32_t socket_up;
  uint32_t dest_ip;          /* host byte order */
  uint32_t dest_port;
  uint32_t windows;
  uint32_t chunks;
  uint32_t bytes;
  uint32_t errors;
  uint32_t last_status;      /* last NetXDuo status from a send (0 = NX_SUCCESS) */
  uint32_t seq;              /* next datagram sequence number */
} app_telem_stats_t;

/* ThreadX init, from tx_application_define(). */
void app_telem_thread_init(void);
void app_telem_thread_entry(ULONG input);

void app_telem_start(void);
void app_telem_stop(void);
int  app_telem_running(void);
void app_telem_set_dest(uint32_t ip, uint32_t port);
void app_telem_get_stats(app_telem_stats_t *out);

#endif
