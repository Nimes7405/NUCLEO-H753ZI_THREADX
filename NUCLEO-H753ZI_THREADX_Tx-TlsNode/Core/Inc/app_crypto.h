#ifndef APP_CRYPTO_H
#define APP_CRYPTO_H

#include <stdint.h>

/*
 * mbedTLS bring-up for the TLS node (route 2 P2).
 *
 *  - static allocator: every mbedtls_calloc() comes out of a fixed buffer in
 *    D2 SRAM, nothing from the libc heap;
 *  - mbedtls_printf() goes through the USART3 console;
 *  - DWT cycle counter enabled for the handshake / rate measurements.
 */

/* Call from main() before tx_kernel_enter(). */
void app_crypto_init(void);

/* Runs the mbedTLS module self-tests (AES/GCM/CCM/SHA-1/SHA-256/MD5,
 * CTR-DRBG, HMAC-DRBG, entropy, base64, ECP, RSA, X.509) and prints one line
 * per module with the cycle count. Returns 0 when every module passed.
 *
 * The ST alt drivers keep one shared CRYP/HASH context per call and mbedTLS is
 * built without MBEDTLS_THREADING_C here, so do not run this while a TLS
 * session is active. */
int app_crypto_selftest(void);

/* Static mbedTLS heap: bytes in use now, peak, total size. */
void app_crypto_heap(uint32_t *cur, uint32_t *peak, uint32_t *total);

/* One mbedTLS session at a time: mbedTLS is built without MBEDTLS_THREADING_C
 * and the ST alt drivers share the CRYP/HASH registers, so the TLS thread, the
 * DTLS thread and `crypto selftest` take this mutex around a session.
 * app_crypto_thread_init() creates it; call from tx_application_define(). */
void app_crypto_thread_init(void);
int  app_crypto_lock(uint32_t wait_ticks);   /* 0 = locked */
void app_crypto_unlock(void);

#endif /* APP_CRYPTO_H */
