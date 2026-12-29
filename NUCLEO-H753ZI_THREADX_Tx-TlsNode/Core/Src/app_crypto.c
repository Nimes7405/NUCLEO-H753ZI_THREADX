/**
  ******************************************************************************
  * @file    Core/Src/app_crypto.c
  * @brief   mbedTLS init and module self-tests on the NUCLEO-H753ZI.
  *
  *   Hardware acceleration comes from the ST alt drivers (aes_alt.c, etc.):
  *     - AES/CCM  -> CRYP (CRYP_BYTE_SWAP byte-stream path, see CRYP-Probe)
  *     - SHA-1/SHA-256/MD5 -> HASH
  *     - entropy  -> RNG (HSI48 kernel clock, set up in main.c)
  *   GCM has no alt driver: mbedTLS builds it on top of the AES-ECB calls,
  *   which land in the CRYP driver.
  ******************************************************************************
  */

#include "app_crypto.h"
#include "app_console.h"
#include "main.h"

#include "mbedtls/platform.h"
#include "mbedtls/memory_buffer_alloc.h"
#include "mbedtls/version.h"

#include "mbedtls/aes.h"
#include "mbedtls/base64.h"
#include "mbedtls/ccm.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/gcm.h"
#include "mbedtls/hmac_drbg.h"
#include "mbedtls/md5.h"
#include "mbedtls/rsa.h"
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define CRYPTO_HEAP_BYTES  (128U * 1024U)

/* CPU-only mbedTLS heap. D2 SRAM keeps it out of the 128 KB non-cacheable AXI
   window that Ethernet/DMA depend on; nothing here is touched by the DMA. */
static uint8_t crypto_heap[CRYPTO_HEAP_BYTES]
    __attribute__((section(".d2_cpu"), aligned(32)));

static int crypto_trace(const char *fmt, ...)
{
  char line[192];
  va_list args;
  int len;

  va_start(args, fmt);
  len = vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);
  if (len > 0)
  {
    con_printf("%s", line);
  }
  return len;
}

void app_crypto_init(void)
{
  mbedtls_memory_buffer_alloc_init(crypto_heap, sizeof(crypto_heap));
  (void)mbedtls_platform_set_printf(crypto_trace);

  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0U;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

/* ---- single crypto session ------------------------------------------------ */

static TX_MUTEX crypto_session_mutex;
static uint8_t  crypto_session_mutex_ready;

void app_crypto_thread_init(void)
{
  if (tx_mutex_create(&crypto_session_mutex, "crypto", TX_INHERIT) != TX_SUCCESS)
  {
    Error_Handler();
  }
  crypto_session_mutex_ready = 1U;
}

int app_crypto_lock(uint32_t wait_ticks)
{
  if (crypto_session_mutex_ready == 0U)
  {
    return -1;
  }
  return (tx_mutex_get(&crypto_session_mutex, (ULONG)wait_ticks) == TX_SUCCESS) ? 0 : -1;
}

void app_crypto_unlock(void)
{
  if (crypto_session_mutex_ready != 0U)
  {
    (void)tx_mutex_put(&crypto_session_mutex);
  }
}

void app_crypto_heap(uint32_t *cur, uint32_t *peak, uint32_t *total)
{
  size_t cur_used = 0U;
  size_t cur_blocks = 0U;
  size_t max_used = 0U;
  size_t max_blocks = 0U;

  mbedtls_memory_buffer_alloc_cur_get(&cur_used, &cur_blocks);
  mbedtls_memory_buffer_alloc_max_get(&max_used, &max_blocks);
  (void)cur_blocks;
  (void)max_blocks;

  if (cur != NULL)   { *cur = (uint32_t)cur_used; }
  if (peak != NULL)  { *peak = (uint32_t)max_used; }
  if (total != NULL) { *total = (uint32_t)sizeof(crypto_heap); }
}

typedef struct
{
  const char *name;
  int (*fn)(int verbose);
} crypto_test_t;

static const crypto_test_t selftests[] = {
    {"aes",       mbedtls_aes_self_test},
    {"gcm",       mbedtls_gcm_self_test},
    {"ccm",       mbedtls_ccm_self_test},
    {"sha256",    mbedtls_sha256_self_test},
    {"sha1",      mbedtls_sha1_self_test},
    {"md5",       mbedtls_md5_self_test},
    {"ctr_drbg",  mbedtls_ctr_drbg_self_test},
    {"hmac_drbg", mbedtls_hmac_drbg_self_test},
    {"entropy",   mbedtls_entropy_self_test},
    {"base64",    mbedtls_base64_self_test},
    {"ecp",       mbedtls_ecp_self_test},
    {"rsa",       mbedtls_rsa_self_test},
    {"x509",      mbedtls_x509_self_test},
};

int app_crypto_selftest(void)
{
  char version[24];
  uint32_t passed = 0U;
  uint32_t failed = 0U;
  uint32_t cur = 0U;
  uint32_t peak = 0U;
  uint32_t total = 0U;

  (void)mbedtls_version_get_string_full(version);
  con_printf("crypto: mbedTLS %s, %lu tests (hardware CRYP/HASH/RNG)\r\n",
             version, (unsigned long)(sizeof(selftests) / sizeof(selftests[0])));

  for (uint32_t i = 0U; i < (sizeof(selftests) / sizeof(selftests[0])); i++)
  {
    uint32_t t0 = DWT->CYCCNT;
    int rc = selftests[i].fn(0);
    uint32_t cycles = DWT->CYCCNT - t0;

    if (rc == 0)
    {
      passed++;
    }
    else
    {
      failed++;
    }
    con_printf("crypto: %-9s %-4s %7lu ms  (%lu cycles)\r\n",
               selftests[i].name, (rc == 0) ? "PASS" : "FAIL",
               (unsigned long)(cycles / (SystemCoreClock / 1000UL)),
               (unsigned long)cycles);
  }

  app_crypto_heap(&cur, &peak, &total);
  con_printf("crypto: pass=%lu fail=%lu  heap cur=%lu peak=%lu total=%lu\r\n",
             (unsigned long)passed, (unsigned long)failed,
             (unsigned long)cur, (unsigned long)peak, (unsigned long)total);
  return (failed == 0U) ? 0 : -1;
}
