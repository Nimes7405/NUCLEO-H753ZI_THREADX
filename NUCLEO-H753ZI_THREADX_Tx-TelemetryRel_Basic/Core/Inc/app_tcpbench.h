#ifndef APP_TCPBENCH_H
#define APP_TCPBENCH_H

#include <stdint.h>
#include "tx_api.h"

/*
 * TCP throughput endpoint on port 5006 (P4).
 *
 * A client connects and sends one 12-byte request (all little endian):
 *
 *   u32 magic = 0x31544254 ("TBT1")
 *   u32 op    0 = sink (PC -> board), 1 = source (board -> PC)
 *   u32 length bytes to transfer
 *
 * The board answers with a 16-byte ready record (magic "TBR1", status 0),
 * transfers exactly `length` bytes, then sends a final 16-byte summary
 * (magic "TBR1", status, bytes, elapsed_ms) and closes the connection.
 *
 * Source data is a deterministic 1460-byte pattern owned by the board:
 * byte at stream offset p = 0xA5 ^ ((p % 1460) & 0xFF), so the PC can verify
 * the stream instead of just counting bytes.
 */

#define APP_TCPBENCH_PORT       5006U
#define APP_TCPBENCH_REQ_MAGIC  0x31544254UL   /* "TBT1" */
#define APP_TCPBENCH_RSP_MAGIC  0x31524254UL   /* "TBR1" */
#define APP_TCPBENCH_OP_SINK    0U
#define APP_TCPBENCH_OP_SOURCE  1U
#define APP_TCPBENCH_CHUNK      1460U

typedef struct
{
  uint32_t listening;
  uint32_t port;
  uint32_t connections;
  uint32_t sink_runs;
  uint32_t source_runs;
  uint32_t last_bytes;
  uint32_t last_ms;
  uint32_t errors;
  uint32_t last_status;
} app_tcpbench_stats_t;

void app_tcpbench_thread_init(void);
void app_tcpbench_thread_entry(ULONG input);
void app_tcpbench_get_stats(app_tcpbench_stats_t *out);

#endif
