#ifndef APP_DTLS_H
#define APP_DTLS_H

#include <stdint.h>

/*
 * mbedTLS DTLS 1.2 server on a NetXDuo UDP socket (route 2 P2).
 *
 * Listens on APP_DTLS_PORT, one session at a time (latched to the address of
 * the first datagram). After the handshake it serves the line protocol
 * ping / stat / echo <text> / quit from app_dtls.c.
 */

#define APP_DTLS_PORT           8444U

typedef struct
{
  uint32_t listening;
  uint32_t port;
  uint32_t sessions;
  uint32_t active;

  uint32_t handshakes_ok;
  uint32_t handshakes_fail;
  uint32_t hs_last_cycles;
  uint32_t hs_min_cycles;
  uint32_t hs_max_cycles;

  uint32_t rx_bytes;
  uint32_t tx_bytes;
  uint32_t errors;
  uint32_t last_error;
  uint32_t last_client;

  char     cipher[48];
} app_dtls_stats_t;

/* Creates the DTLS server thread; call from tx_application_define(). */
void app_dtls_thread_init(void);

void app_dtls_get_stats(app_dtls_stats_t *out);

#endif /* APP_DTLS_H */
