#ifndef APP_TLS_H
#define APP_TLS_H

#include <stdint.h>

/*
 * mbedTLS TLS 1.2 server on a NetXDuo TCP socket (route 2 P2).
 *
 * Listens on APP_TLS_PORT, one session at a time. After the handshake it
 * serves a line protocol (see app_tls.c for the command list):
 *   ping / stat / echo <text> / stream <n> / uplink <n> / quit
 */

#define APP_TLS_PORT            8443U

typedef struct
{
  uint32_t listening;
  uint32_t port;
  uint32_t connections;
  uint32_t active;            /* 1 while a session is in progress */

  uint32_t handshakes_ok;
  uint32_t handshakes_fail;
  uint32_t hs_last_cycles;    /* DWT cycles of the last successful handshake */
  uint32_t hs_min_cycles;
  uint32_t hs_max_cycles;

  uint32_t rx_bytes;          /* TLS payload bytes decrypted (all records) */
  uint32_t tx_bytes;          /* TLS payload bytes encrypted (all records) */
  uint32_t last_stream_bytes;
  uint32_t last_stream_ms;
  uint32_t last_uplink_bytes;
  uint32_t last_uplink_ms;

  uint32_t errors;
  uint32_t last_error;        /* magnitude of the last negative mbedTLS error */
  uint32_t last_client;       /* IPv4 of the last client, host byte order */

  char     cipher[48];        /* negotiated cipher suite of the last handshake */
} app_tls_stats_t;

/* Creates the TLS server thread; call from tx_application_define(). The thread
   waits for NetXDuo to come up before it binds the port. */
void app_tls_thread_init(void);

void app_tls_get_stats(app_tls_stats_t *out);

#endif /* APP_TLS_H */
