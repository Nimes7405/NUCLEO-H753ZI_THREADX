/**
  ******************************************************************************
  * @file    Core/Src/main.c
  * @brief   NUCLEO-H753ZI CRYP/HASH/RNG probe (route 2 P2 prerequisite).
  *
  *   Answers the questions that have to be settled before mbedTLS is wired
  *   into NetXDuo:
  *     1. do CRYP (AES-ECB/GCM), HASH (SHA-256/SHA-1/HMAC) and RNG pass the
  *        standard known-answer tests on this chip;
  *     2. what is the byte-order contract of the CRYP HAL when the input is a
  *        plain byte stream (a TLS record has a 13-byte AAD, which is not a
  *        multiple of the 4-byte word);
  *     3. how fast are AES-GCM, SHA-256 and the RNG (DWT cycle counter);
  *     4. which RNG clock source is selected and what the RNG health flags
  *        look like after 1024 words.
  *
  *   The suite runs once at boot, prints a report over USART3 (115200), stays
  *   in a poll loop where any key re-prints the report and 'r' re-runs the
  *   tests, and mirrors the summary in cryp_* variables for OpenOCD.
  ******************************************************************************
  */

#include "main.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* -------------------------------------------------------------------------- */
/* build identity                                                             */
/* -------------------------------------------------------------------------- */

#ifndef PROBE_GIT
#define PROBE_GIT "unknown"
#endif
#ifndef PROBE_OPT
#define PROBE_OPT "unknown"
#endif

/* -------------------------------------------------------------------------- */
/* report                                                                     */
/* -------------------------------------------------------------------------- */

#define REPORT_MAX   16U
#define REPORT_NAME  40U
#define REPORT_TEXT  72U

typedef struct
{
  char     name[REPORT_NAME];
  char     extra[REPORT_TEXT];
  uint8_t  pass;
  uint32_t cycles;
  uint32_t kbit_s;      /* 0 = not a throughput test */
} report_line_t;

static report_line_t report[REPORT_MAX];
static uint32_t report_count;
static uint32_t report_pass;
static uint32_t report_fail;

/* OpenOCD-observable summary (also drives the LEDs). */
volatile uint32_t cryp_runs;
volatile uint32_t cryp_status;            /* 0 = every required test passed */
volatile uint32_t cryp_pass_count;
volatile uint32_t cryp_fail_count;
volatile uint32_t cryp_core_clock;
volatile uint32_t cryp_gcm_enc_cycles;    /* 8 x 4 KiB encrypt + tag */
volatile uint32_t cryp_gcm_enc_kbit_s;
volatile uint32_t cryp_gcm_dec_cycles;    /* 8 x 4 KiB decrypt + tag */
volatile uint32_t cryp_gcm_dec_kbit_s;
volatile uint32_t cryp_ctr_cycles;        /* 8 x 4 KiB AES-CTR, AES core only */
volatile uint32_t cryp_ctr_kbit_s;
volatile uint32_t cryp_sha256_cycles;     /* 16 KiB SHA-256 */
volatile uint32_t cryp_sha256_kbit_s;
volatile uint32_t cryp_rng_cycles;        /* 1024 words */
volatile uint32_t cryp_rng_words_s;
volatile uint32_t cryp_gcm_tls_mode;      /* 0 NO_SWAP, 1 BYTE_SWAP, ~0 = none */
volatile uint32_t cryp_gcm_noswap_bits;   /* bit0 enc, bit1 tag, raw byte buffer */
volatile uint32_t cryp_gcm_byteswap_bits; /* bit0 enc, bit1 tag, raw byte buffer */

/* -------------------------------------------------------------------------- */
/* console (USART3, polled)                                                   */
/* -------------------------------------------------------------------------- */

static UART_HandleTypeDef huart3;

static void console_init(void)
{
  huart3.Instance                    = CONSOLE_UART;
  huart3.Init.BaudRate               = CONSOLE_BAUD;
  huart3.Init.WordLength             = UART_WORDLENGTH_8B;
  huart3.Init.StopBits               = UART_STOPBITS_1;
  huart3.Init.Parity                 = UART_PARITY_NONE;
  huart3.Init.Mode                   = UART_MODE_TX_RX;
  huart3.Init.HwFlowCtl              = UART_HWCONTROL_NONE;
  huart3.Init.OverSampling           = UART_OVERSAMPLING_16;
  huart3.Init.OneBitSampling         = UART_ONE_BIT_SAMPLE_DISABLE;
  huart3.Init.ClockPrescaler         = UART_PRESCALER_DIV1;
  huart3.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;
  if (HAL_UART_Init(&huart3) != HAL_OK)
  {
    Error_Handler();
  }
}

static void con_printf(const char *fmt, ...)
{
  char line[200];
  va_list args;
  int len;

  va_start(args, fmt);
  len = vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);

  if (len > 0)
  {
    if ((unsigned)len >= sizeof(line))
    {
      len = (int)sizeof(line) - 1;
    }
    (void)HAL_UART_Transmit(&huart3, (uint8_t *)line, (uint16_t)len, 100U);
  }
}

/* -------------------------------------------------------------------------- */
/* DWT cycle counter                                                          */
/* -------------------------------------------------------------------------- */

static void dwt_init(void)
{
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0U;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static uint32_t rate_kbit_s(uint32_t bytes, uint32_t cycles)
{
  uint64_t num;

  if (cycles == 0U)
  {
    return 0U;
  }
  num = (uint64_t)bytes * 8ULL * (uint64_t)cryp_core_clock;
  return (uint32_t)(num / (uint64_t)cycles / 1000ULL);
}

/* -------------------------------------------------------------------------- */
/* clock                                                                      */
/* -------------------------------------------------------------------------- */

static void SystemClock_Config(void)
{
  RCC_OscInitTypeDef osc = {0};
  RCC_ClkInitTypeDef clk = {0};
  RCC_PeriphCLKInitTypeDef pclk = {0};
  uint32_t t0;

  if (HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY) != HAL_OK) { Error_Handler(); }

  t0 = HAL_GetTick();
  while (!__HAL_PWR_GET_FLAG(PWR_FLAG_ACTVOSRDY))
  {
    if ((HAL_GetTick() - t0) > 100U) { Error_Handler(); }
  }

  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
  t0 = HAL_GetTick();
  while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY))
  {
    if ((HAL_GetTick() - t0) > 100U) { Error_Handler(); }
  }

  osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  osc.HSEState       = RCC_HSE_BYPASS;
  osc.HSIState       = RCC_HSI_OFF;
  osc.CSIState       = RCC_CSI_OFF;
  osc.PLL.PLLState   = RCC_PLL_ON;
  osc.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
  osc.PLL.PLLM       = 4;
  osc.PLL.PLLN       = 400;
  osc.PLL.PLLP       = 2;
  osc.PLL.PLLQ       = 4;
  osc.PLL.PLLR       = 2;
  osc.PLL.PLLRGE     = RCC_PLL1VCIRANGE_1;
  osc.PLL.PLLVCOSEL  = RCC_PLL1VCOWIDE;
  if (HAL_RCC_OscConfig(&osc) != HAL_OK) { Error_Handler(); }

  clk.ClockType      = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                       RCC_CLOCKTYPE_D1PCLK1 | RCC_CLOCKTYPE_PCLK1 |
                       RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_D3PCLK1;
  clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
  clk.SYSCLKDivider  = RCC_SYSCLK_DIV1;
  clk.AHBCLKDivider  = RCC_HCLK_DIV2;
  clk.APB3CLKDivider = RCC_APB3_DIV2;
  clk.APB1CLKDivider = RCC_APB1_DIV2;
  clk.APB2CLKDivider = RCC_APB2_DIV2;
  clk.APB4CLKDivider = RCC_APB4_DIV2;
  if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK) { Error_Handler(); }

  /* RNG kernel clock: HSI48 (48 MHz, the RNG's rated clock). The reset
     selection is already HSI48, but the oscillator is off after reset, so it
     has to be enabled and waited for first. */
  __HAL_RCC_HSI48_ENABLE();
  t0 = HAL_GetTick();
  while (__HAL_RCC_GET_FLAG(RCC_FLAG_HSI48RDY) == 0U)
  {
    if ((HAL_GetTick() - t0) > 100U) { Error_Handler(); }
  }
  pclk.PeriphClockSelection = RCC_PERIPHCLK_RNG;
  pclk.RngClockSelection    = RCC_RNGCLKSOURCE_HSI48;
  if (HAL_RCCEx_PeriphCLKConfig(&pclk) != HAL_OK) { Error_Handler(); }

  __HAL_RCC_CSI_ENABLE();
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  HAL_EnableCompensationCell();
}

static void gpio_init(void)
{
  GPIO_InitTypeDef gpio = {0};

  LED_GPIO_CLK_ENABLE();
  gpio.Pin   = LED1_PIN | LED3_PIN;
  gpio.Mode  = GPIO_MODE_OUTPUT_PP;
  gpio.Pull  = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(LED1_GPIO_PORT, &gpio);
  HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LED3_GPIO_PORT, LED3_PIN, GPIO_PIN_RESET);
}

/* -------------------------------------------------------------------------- */
/* CRYP                                                                       */
/* -------------------------------------------------------------------------- */

static CRYP_HandleTypeDef hcryp;
static uint8_t cryp_inited;

static void cryp_configure(const uint32_t *key, uint32_t keysize,
                           uint32_t algorithm, uint32_t *icb,
                           uint32_t *aad, uint32_t aad_len,
                           uint32_t datatype, uint32_t width)
{
  if (cryp_inited != 0U)
  {
    (void)HAL_CRYP_DeInit(&hcryp);
  }
  memset(&hcryp, 0, sizeof(hcryp));
  hcryp.Instance             = CRYP;
  hcryp.Init.DataType        = datatype;
  hcryp.Init.KeySize         = keysize;
  hcryp.Init.pKey            = (uint32_t *)(uintptr_t)key;
  hcryp.Init.pInitVect       = icb;
  hcryp.Init.Algorithm       = algorithm;
  hcryp.Init.Header          = aad;
  hcryp.Init.HeaderSize      = aad_len;
  hcryp.Init.B0              = NULL;
  hcryp.Init.DataWidthUnit   = width;
  hcryp.Init.HeaderWidthUnit = width;
  hcryp.Init.KeyIVConfigSkip = CRYP_KEYIVCONFIG_ALWAYS;
  (void)HAL_CRYP_Init(&hcryp);
  cryp_inited = 1U;
}

static uint8_t gcm_encrypt(const uint32_t *key, uint32_t keysize, uint32_t *icb,
                           uint32_t *aad, uint32_t aad_len,
                           uint32_t *in, uint32_t size, uint32_t *out,
                           uint32_t *tag, uint32_t datatype, uint32_t width)
{
  cryp_configure(key, keysize, CRYP_AES_GCM, icb, aad, aad_len, datatype, width);
  if (HAL_CRYP_Encrypt(&hcryp, in, (uint16_t)size, out, 1000U) != HAL_OK)
  {
    return 0U;
  }
  return (HAL_CRYPEx_AESGCM_GenerateAuthTAG(&hcryp, tag, 1000U) == HAL_OK) ? 1U : 0U;
}

static uint8_t gcm_decrypt(const uint32_t *key, uint32_t keysize, uint32_t *icb,
                           uint32_t *aad, uint32_t aad_len,
                           uint32_t *in, uint32_t size, uint32_t *out,
                           uint32_t *tag, uint32_t datatype, uint32_t width)
{
  cryp_configure(key, keysize, CRYP_AES_GCM, icb, aad, aad_len, datatype, width);
  if (HAL_CRYP_Decrypt(&hcryp, in, (uint16_t)size, out, 1000U) != HAL_OK)
  {
    return 0U;
  }
  return (HAL_CRYPEx_AESGCM_GenerateAuthTAG(&hcryp, tag, 1000U) == HAL_OK) ? 1U : 0U;
}

static uint8_t aes_ecb(const uint32_t *key, uint32_t keysize, uint32_t *in,
                       uint32_t *out, uint32_t words, uint8_t decrypt)
{
  HAL_StatusTypeDef rc;

  cryp_configure(key, keysize, CRYP_AES_ECB, NULL, NULL, 0U,
                 CRYP_NO_SWAP, CRYP_DATAWIDTHUNIT_WORD);
  if (decrypt != 0U)
  {
    rc = HAL_CRYP_Decrypt(&hcryp, in, (uint16_t)words, out, 1000U);
  }
  else
  {
    rc = HAL_CRYP_Encrypt(&hcryp, in, (uint16_t)words, out, 1000U);
  }
  return (rc == HAL_OK) ? 1U : 0U;
}

/* ---- known-answer vectors ------------------------------------------------ */

/* NIST SP 800-38D / FIPS-197, stored as big-endian 32-bit words: that is the
   convention the CRYP HAL expects (see the TLS-shape test for the byte-stream
   side). The GCM vector is the 60-byte payload / 20-byte AAD / 12-byte IV case
   with the initial counter block at 2 (IV || 0x00000002). */
static uint32_t ecb_key[4] = {0x00010203U, 0x04050607U, 0x08090a0bU, 0x0c0d0e0fU};
static uint32_t ecb_pt[4]  = {0x00112233U, 0x44556677U, 0x8899aabbU, 0xccddeeffU};
static uint32_t ecb_ct[4]  = {0x69c4e0d8U, 0x6a7b0430U, 0xd8cdb780U, 0x70b4c55aU};

static uint32_t kat_key128[4] = {0xfeffe992U, 0x8665731cU, 0x6d6a8f94U, 0x67308308U};
static uint32_t kat_key256[8] = {0xfeffe992U, 0x8665731cU, 0x6d6a8f94U, 0x67308308U,
                                 0xfeffe992U, 0x8665731cU, 0x6d6a8f94U, 0x67308308U};
static uint32_t kat_icb[4]    = {0xcafebabeU, 0xfacedbadU, 0xdecaf888U, 0x00000002U};
static uint32_t kat_aad[5]    = {0xfeedfaceU, 0xdeadbeefU, 0xfeedfaceU, 0xdeadbeefU, 0xabaddad2U};
static uint32_t kat_plain[15] = {0xd9313225U, 0xf88406e5U, 0xa55909c5U, 0xaff5269aU,
                                 0x86a7a953U, 0x1534f7daU, 0x2e4c303dU, 0x8a318a72U,
                                 0x1c3c0c95U, 0x95680953U, 0x2fcf0e24U, 0x49a6b525U,
                                 0xb16aedf5U, 0xaa0de657U, 0xba637b39U};
static uint32_t kat_ct128[15] = {0x42831ec2U, 0x21777424U, 0x4b7221b7U, 0x84d0d49cU,
                                 0xe3aa212fU, 0x2c02a4e0U, 0x35c17e23U, 0x29aca12eU,
                                 0x21d514b2U, 0x5466931cU, 0x7d8f6a5aU, 0xac84aa05U,
                                 0x1ba30b39U, 0x6a0aac97U, 0x3d58e091U};
static uint32_t kat_tag128[4] = {0x5bc94fbcU, 0x3221a5dbU, 0x94fae95aU, 0xe7121a47U};
static uint32_t kat_ct256[15] = {0x522dc1f0U, 0x99567d07U, 0xf47f37a3U, 0x2a84427dU,
                                 0x643a8cdcU, 0xbfe5c0c9U, 0x7598a2bdU, 0x2555d1aaU,
                                 0x8cb08e48U, 0x590dbb3dU, 0xa7b08b10U, 0x56828838U,
                                 0xc5f61e63U, 0x93ba7a0aU, 0xbcc9f662U};
static uint32_t kat_tag256[4] = {0x76fc6eceU, 0x0f4e1768U, 0xcddf8853U, 0xbb2d551bU};

/* TLS record shape: AES-128-GCM, 12-byte IV, 13-byte AAD (5-byte header +
   8-byte sequence number), 60-byte payload, IV || 0x00000002 as ICB.
   Reference computed with Python `cryptography` AESGCM. */
static uint32_t tls_key[4] = {0x00010203U, 0x04050607U, 0x08090a0bU, 0x0c0d0e0fU};
static uint32_t tls_icb[4] = {0xa0a1a2a3U, 0xa4a5a6a7U, 0xa8a9aaabU, 0x00000002U};
static uint8_t tls_aad[16] __attribute__((aligned(32))) = {
  0x17U, 0x03U, 0x03U, 0x00U, 0x3cU, 0x00U, 0x00U, 0x00U,
  0x00U, 0x00U, 0x00U, 0x00U, 0x01U
};
static uint8_t tls_pt[64] __attribute__((aligned(32))) = {
  0x00U, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U,
  0x08U, 0x09U, 0x0aU, 0x0bU, 0x0cU, 0x0dU, 0x0eU, 0x0fU,
  0x10U, 0x11U, 0x12U, 0x13U, 0x14U, 0x15U, 0x16U, 0x17U,
  0x18U, 0x19U, 0x1aU, 0x1bU, 0x1cU, 0x1dU, 0x1eU, 0x1fU,
  0x20U, 0x21U, 0x22U, 0x23U, 0x24U, 0x25U, 0x26U, 0x27U,
  0x28U, 0x29U, 0x2aU, 0x2bU, 0x2cU, 0x2dU, 0x2eU, 0x2fU,
  0x30U, 0x31U, 0x32U, 0x33U, 0x34U, 0x35U, 0x36U, 0x37U,
  0x38U, 0x39U, 0x3aU, 0x3bU
};
static uint8_t tls_ct_ref[64] __attribute__((aligned(32))) = {
  0xaaU, 0x87U, 0x3aU, 0xb8U, 0x7aU, 0x8cU, 0x35U, 0x0dU,
  0x82U, 0x71U, 0xbfU, 0x0bU, 0x4aU, 0x1fU, 0xbeU, 0x6fU,
  0x43U, 0xffU, 0x31U, 0x1bU, 0x97U, 0x02U, 0x2bU, 0xb8U,
  0x3dU, 0x09U, 0x6bU, 0x80U, 0x5eU, 0x90U, 0x91U, 0xb7U,
  0xbaU, 0x82U, 0x67U, 0x12U, 0x2bU, 0xcfU, 0xcaU, 0x4aU,
  0x57U, 0xf7U, 0xc8U, 0xefU, 0x83U, 0xf6U, 0x27U, 0xffU,
  0x8cU, 0x65U, 0x7eU, 0x7aU, 0x07U, 0xb4U, 0xa0U, 0xdaU,
  0xbaU, 0x0fU, 0xb4U, 0xf1U
};
static uint8_t tls_tag_ref[16] __attribute__((aligned(32))) = {
  0x23U, 0x20U, 0x6aU, 0xaaU, 0x6bU, 0x4cU, 0xdbU, 0x0dU,
  0x9eU, 0x38U, 0xfeU, 0xa5U, 0xa8U, 0xdeU, 0x60U, 0xfaU
};

/* 4 KiB throughput payload: byte i is (i & 0xFF), packed as big-endian words.
   No AAD, same key/IV as the TLS vector. Reference: AA87... (first block),
   tag 0B40ABCD6FE83978F20ACB413B32DCC9. */
static uint32_t tp_key[4] = {0x00010203U, 0x04050607U, 0x08090a0bU, 0x0c0d0e0fU};
static uint32_t tp_icb[4] = {0xa0a1a2a3U, 0xa4a5a6a7U, 0xa8a9aaabU, 0x00000002U};
static const uint32_t tp_ct_head[4] = {0xaa873ab8U, 0x7a8c350dU, 0x8271bf0bU, 0x4a1fbe6fU};
static const uint32_t tp_tag[4]     = {0x0b40abcdU, 0x6fe83978U, 0xf20acb41U, 0x3b32dcc9U};

/* -------------------------------------------------------------------------- */
/* report helpers                                                             */
/* -------------------------------------------------------------------------- */

static report_line_t *rpt_new(const char *name)
{
  report_line_t *line;

  if (report_count >= REPORT_MAX)
  {
    report_count = REPORT_MAX - 1U;
  }
  line = &report[report_count];
  report_count++;
  memset(line, 0, sizeof(*line));
  (void)strncpy(line->name, name, sizeof(line->name) - 1U);
  return line;
}

static void rpt_done(report_line_t *line, uint8_t pass)
{
  line->pass = (pass != 0U) ? 1U : 0U;
  if (line->pass != 0U)
  {
    report_pass++;
  }
  else
  {
    report_fail++;
  }
}

/* -------------------------------------------------------------------------- */
/* tests                                                                      */
/* -------------------------------------------------------------------------- */

static void test_aes_ecb(void)
{
  report_line_t *line = rpt_new("aes128-ecb KAT");
  static uint32_t out[4] __attribute__((aligned(32)));
  static uint32_t back[4] __attribute__((aligned(32)));
  uint8_t ok;
  uint32_t t0;

  memset(out, 0, sizeof(out));
  memset(back, 0, sizeof(back));
  t0 = DWT->CYCCNT;
  ok = aes_ecb(ecb_key, CRYP_KEYSIZE_128B, ecb_pt, out, 4U, 0U);
  ok = (uint8_t)((ok != 0U) && (memcmp(out, ecb_ct, 16U) == 0));
  ok = (uint8_t)((ok != 0U) && (aes_ecb(ecb_key, CRYP_KEYSIZE_128B, ecb_ct, back, 4U, 1U) != 0U));
  ok = (uint8_t)((ok != 0U) && (memcmp(back, ecb_pt, 16U) == 0));
  line->cycles = DWT->CYCCNT - t0;

  (void)snprintf(line->extra, sizeof(line->extra), "enc=%u dec=%u",
                 (memcmp(out, ecb_ct, 16U) == 0) ? 1U : 0U,
                 (memcmp(back, ecb_pt, 16U) == 0) ? 1U : 0U);
  rpt_done(line, ok);
}

static void test_gcm_kat(const char *name, uint32_t *key, uint32_t keysize,
                         uint32_t *ct_ref, uint32_t *tag_ref)
{
  report_line_t *line = rpt_new(name);
  static uint32_t ct[15] __attribute__((aligned(32)));
  static uint32_t back[15] __attribute__((aligned(32)));
  static uint32_t tag[4] __attribute__((aligned(32)));
  static uint32_t tag_dec[4] __attribute__((aligned(32)));
  uint32_t flags = 0U;
  uint32_t t0;

  memset(ct, 0, sizeof(ct));
  memset(back, 0, sizeof(back));
  memset(tag, 0, sizeof(tag));
  memset(tag_dec, 0, sizeof(tag_dec));

  t0 = DWT->CYCCNT;
  if ((gcm_encrypt(key, keysize, kat_icb, kat_aad, 5U, kat_plain, 15U, ct, tag,
                   CRYP_NO_SWAP, CRYP_DATAWIDTHUNIT_WORD) != 0U) &&
      (memcmp(ct, ct_ref, 60U) == 0))
  {
    flags |= 1U;
  }
  if (memcmp(tag, tag_ref, 16U) == 0)
  {
    flags |= 2U;
  }
  if ((gcm_decrypt(key, keysize, kat_icb, kat_aad, 5U, ct_ref, 15U, back, tag_dec,
                   CRYP_NO_SWAP, CRYP_DATAWIDTHUNIT_WORD) != 0U) &&
      (memcmp(back, kat_plain, 60U) == 0))
  {
    flags |= 4U;
  }
  if (memcmp(tag_dec, tag_ref, 16U) == 0)
  {
    flags |= 8U;
  }
  line->cycles = DWT->CYCCNT - t0;

  (void)snprintf(line->extra, sizeof(line->extra), "enc=%u tag=%u dec=%u dtag=%u",
                 ((flags & 1U) != 0U) ? 1U : 0U, ((flags & 2U) != 0U) ? 1U : 0U,
                 ((flags & 4U) != 0U) ? 1U : 0U, ((flags & 8U) != 0U) ? 1U : 0U);
  rpt_done(line, (flags == 0x0FU) ? 1U : 0U);
}

static void test_gcm_tls_shape(void)
{
  report_line_t *line = rpt_new("gcm tls-shape 13B AAD");
  static uint32_t ct[16] __attribute__((aligned(32)));
  static uint32_t tag[4] __attribute__((aligned(32)));
  uint32_t bits[2] = {0U, 0U};
  uint32_t i;

  /* Same byte buffers passed straight through as uint32_t*: mode 0 with the
     default CRYP_NO_SWAP, mode 1 with CRYP_BYTE_SWAP (8-bit data type). */
  for (i = 0U; i < 2U; i++)
  {
    memset(ct, 0, sizeof(ct));
    memset(tag, 0, sizeof(tag));
    if (gcm_encrypt(tls_key, CRYP_KEYSIZE_128B, tls_icb,
                    (uint32_t *)(uintptr_t)tls_aad, 13U,
                    (uint32_t *)(uintptr_t)tls_pt, 60U, ct, tag,
                    (i == 0U) ? CRYP_NO_SWAP : CRYP_BYTE_SWAP,
                    CRYP_DATAWIDTHUNIT_BYTE) != 0U)
    {
      if (memcmp(ct, tls_ct_ref, 60U) == 0)
      {
        bits[i] |= 1U;
      }
      if (memcmp(tag, tls_tag_ref, 16U) == 0)
      {
        bits[i] |= 2U;
      }
    }
  }

  cryp_gcm_noswap_bits = bits[0];
  cryp_gcm_byteswap_bits = bits[1];
  if (bits[0] == 3U)
  {
    cryp_gcm_tls_mode = 0U;
  }
  else if (bits[1] == 3U)
  {
    cryp_gcm_tls_mode = 1U;
  }
  else
  {
    cryp_gcm_tls_mode = 0xFFFFFFFFU;
  }

  (void)snprintf(line->extra, sizeof(line->extra), "NO_SWAP=%u/%u BYTE_SWAP=%u/%u",
                 ((bits[0] & 1U) != 0U) ? 1U : 0U, ((bits[0] & 2U) != 0U) ? 1U : 0U,
                 ((bits[1] & 1U) != 0U) ? 1U : 0U, ((bits[1] & 2U) != 0U) ? 1U : 0U);
  rpt_done(line, (cryp_gcm_tls_mode != 0xFFFFFFFFU) ? 1U : 0U);
}

#define GCM_BLOCK_BYTES   4096U
#define GCM_BLOCK_WORDS   (GCM_BLOCK_BYTES / 4U)
#define GCM_ROUNDS        8U

static uint32_t gcm_pt[GCM_BLOCK_WORDS] __attribute__((aligned(32)));
static uint32_t gcm_ct[GCM_BLOCK_WORDS] __attribute__((aligned(32)));
static uint32_t gcm_back[GCM_BLOCK_WORDS] __attribute__((aligned(32)));

static void fill_buffers(void)
{
  for (uint32_t i = 0U; i < GCM_BLOCK_WORDS; i++)
  {
    uint32_t b = (i * 4U) & 0xFFU;
    gcm_pt[i] = (b << 24) | ((b + 1U) << 16) | ((b + 2U) << 8) | (b + 3U);
  }
}

static void test_gcm_encrypt_throughput(void)
{
  report_line_t *line = rpt_new("aes128-gcm 4 KiB x8 enc");
  static uint32_t tag[4] __attribute__((aligned(32)));
  uint32_t i;
  uint32_t total = 0U;
  uint8_t ok = 1U;

  for (i = 0U; i < GCM_ROUNDS; i++)
  {
    uint32_t t0;

    cryp_configure(tp_key, CRYP_KEYSIZE_128B, CRYP_AES_GCM, tp_icb, NULL, 0U,
                   CRYP_NO_SWAP, CRYP_DATAWIDTHUNIT_WORD);
    t0 = DWT->CYCCNT;
    if (HAL_CRYP_Encrypt(&hcryp, gcm_pt, (uint16_t)GCM_BLOCK_WORDS, gcm_ct, 1000U) != HAL_OK)
    {
      ok = 0U;
      break;
    }
    if (HAL_CRYPEx_AESGCM_GenerateAuthTAG(&hcryp, tag, 1000U) != HAL_OK)
    {
      ok = 0U;
      break;
    }
    total += DWT->CYCCNT - t0;
  }

  line->cycles  = total;
  line->kbit_s  = rate_kbit_s(GCM_ROUNDS * GCM_BLOCK_BYTES, total);
  cryp_gcm_enc_cycles = total;
  cryp_gcm_enc_kbit_s = line->kbit_s;

  if (ok != 0U)
  {
    ok = (uint8_t)((memcmp(gcm_ct, tp_ct_head, 16U) == 0) &&
                   (memcmp(tag, tp_tag, 16U) == 0));
  }
  (void)snprintf(line->extra, sizeof(line->extra), "ref=%u", (ok != 0U) ? 1U : 0U);
  rpt_done(line, ok);
}

static void test_gcm_decrypt_throughput(void)
{
  report_line_t *line = rpt_new("aes128-gcm 4 KiB x8 dec");
  static uint32_t tag[4] __attribute__((aligned(32)));
  uint32_t i;
  uint32_t total = 0U;
  uint8_t ok = 1U;

  for (i = 0U; i < GCM_ROUNDS; i++)
  {
    uint32_t t0;

    cryp_configure(tp_key, CRYP_KEYSIZE_128B, CRYP_AES_GCM, tp_icb, NULL, 0U,
                   CRYP_NO_SWAP, CRYP_DATAWIDTHUNIT_WORD);
    t0 = DWT->CYCCNT;
    if (HAL_CRYP_Decrypt(&hcryp, gcm_ct, (uint16_t)GCM_BLOCK_WORDS, gcm_back, 1000U) != HAL_OK)
    {
      ok = 0U;
      break;
    }
    if (HAL_CRYPEx_AESGCM_GenerateAuthTAG(&hcryp, tag, 1000U) != HAL_OK)
    {
      ok = 0U;
      break;
    }
    total += DWT->CYCCNT - t0;
  }

  line->cycles  = total;
  line->kbit_s  = rate_kbit_s(GCM_ROUNDS * GCM_BLOCK_BYTES, total);
  cryp_gcm_dec_cycles = total;
  cryp_gcm_dec_kbit_s = line->kbit_s;

  if (ok != 0U)
  {
    ok = (uint8_t)((memcmp(gcm_back, gcm_pt, GCM_BLOCK_BYTES) == 0) &&
                   (memcmp(tag, tp_tag, 16U) == 0));
  }
  (void)snprintf(line->extra, sizeof(line->extra), "roundtrip=%u", (ok != 0U) ? 1U : 0U);
  rpt_done(line, ok);
}

/* ---- AES-CTR: the AES core without GCM/GHASH, as a rate reference ------- */

static void test_ctr_throughput(void)
{
  report_line_t *line = rpt_new("aes128-ctr 4 KiB x8 enc");
  static uint32_t icb[4] = {0xa0a1a2a3U, 0xa4a5a6a7U, 0xa8a9aaabU, 0x00000000U};
  static const uint32_t head_ref[4] = {0x077d6340U, 0xcf271dc4U, 0x5df629deU, 0xf589af61U};
  uint32_t i;
  uint32_t total = 0U;
  uint8_t ok = 1U;

  for (i = 0U; i < GCM_ROUNDS; i++)
  {
    uint32_t t0;

    cryp_configure(tp_key, CRYP_KEYSIZE_128B, CRYP_AES_CTR, icb, NULL, 0U,
                   CRYP_NO_SWAP, CRYP_DATAWIDTHUNIT_WORD);
    t0 = DWT->CYCCNT;
    if (HAL_CRYP_Encrypt(&hcryp, gcm_pt, (uint16_t)GCM_BLOCK_WORDS, gcm_back, 1000U) != HAL_OK)
    {
      ok = 0U;
      break;
    }
    total += DWT->CYCCNT - t0;
  }

  line->cycles = total;
  line->kbit_s = rate_kbit_s(GCM_ROUNDS * GCM_BLOCK_BYTES, total);
  cryp_ctr_cycles = total;
  cryp_ctr_kbit_s = line->kbit_s;

  if (ok != 0U)
  {
    ok = (uint8_t)(memcmp(gcm_back, head_ref, 16U) == 0);
  }
  (void)snprintf(line->extra, sizeof(line->extra), "ref=%u", (ok != 0U) ? 1U : 0U);
  rpt_done(line, ok);
}

/* ---- HASH ---------------------------------------------------------------- */

static HASH_HandleTypeDef hhash;
static uint8_t hash_inited;
static uint8_t digest[32] __attribute__((aligned(32)));

static void hash_reset(void)
{
  if (hash_inited != 0U)
  {
    (void)HAL_HASH_DeInit(&hhash);
  }
  memset(&hhash, 0, sizeof(hhash));
  hash_inited = 0U;
}

static void hash_configure(uint8_t *key, uint32_t keysize)
{
  hash_reset();
  hhash.Init.DataType = HASH_DATATYPE_8B;
  hhash.Init.KeySize  = keysize;
  hhash.Init.pKey     = key;
  (void)HAL_HASH_Init(&hhash);
  hash_inited = 1U;
}

static uint8_t sha256_once(const uint8_t *msg, uint32_t len, uint8_t *out)
{
  hash_configure(NULL, 0U);
  return (HAL_HASHEx_SHA256_Start(&hhash, msg, len, out, 1000U) == HAL_OK) ? 1U : 0U;
}

static void test_sha256_kat(const char *name, const uint8_t *msg, uint32_t len,
                            const uint8_t *ref)
{
  report_line_t *line = rpt_new(name);

  memset(digest, 0, sizeof(digest));
  rpt_done(line, (uint8_t)((sha256_once(msg, len, digest) != 0U) &&
                           (memcmp(digest, ref, 32U) == 0)));
}

static void test_sha1_abc(void)
{
  report_line_t *line = rpt_new("sha1(\"abc\") KAT");
  static const uint8_t msg[3] = {'a', 'b', 'c'};
  static const uint8_t ref[20] = {
    0xa9U, 0x99U, 0x3eU, 0x36U, 0x47U, 0x06U, 0x81U, 0x6aU, 0xbaU, 0x3eU,
    0x25U, 0x71U, 0x78U, 0x50U, 0xc2U, 0x6cU, 0x9cU, 0xd0U, 0xd8U, 0x9dU
  };
  uint8_t ok;

  memset(digest, 0, sizeof(digest));
  hash_configure(NULL, 0U);
  ok = (HAL_HASH_SHA1_Start(&hhash, msg, 3U, digest, 1000U) == HAL_OK) ? 1U : 0U;
  rpt_done(line, (uint8_t)((ok != 0U) && (memcmp(digest, ref, 20U) == 0)));
}

static void test_hmac_sha256(void)
{
  report_line_t *line = rpt_new("hmac-sha256 RFC4231 #1");
  static uint8_t key[20];
  static const uint8_t msg[8] = {'H', 'i', ' ', 'T', 'h', 'e', 'r', 'e'};
  static const uint8_t ref[32] = {
    0xb0U, 0x34U, 0x4cU, 0x61U, 0xd8U, 0xdbU, 0x38U, 0x53U, 0x5cU, 0xa8U, 0xafU, 0xceU,
    0xafU, 0x0bU, 0xf1U, 0x2bU, 0x88U, 0x1dU, 0xc2U, 0x00U, 0xc9U, 0x83U, 0x3dU, 0xa7U,
    0x26U, 0xe9U, 0x37U, 0x6cU, 0x2eU, 0x32U, 0xcfU, 0xf7U
  };
  uint8_t ok;

  memset(key, 0x0b, sizeof(key));
  memset(digest, 0, sizeof(digest));
  hash_configure(key, sizeof(key));
  ok = (HAL_HMACEx_SHA256_Start(&hhash, msg, sizeof(msg), digest, 1000U) == HAL_OK) ? 1U : 0U;
  rpt_done(line, (uint8_t)((ok != 0U) && (memcmp(digest, ref, 32U) == 0)));
}

#define SHA_BIG_BYTES   16384U
static uint8_t sha_big[SHA_BIG_BYTES] __attribute__((aligned(32)));

static void test_sha256_big(void)
{
  report_line_t *line = rpt_new("sha256 16 KiB");
  static const uint8_t ref[32] = {
    0xa1U, 0xf2U, 0x59U, 0xd4U, 0x36U, 0x5eU, 0xd4U, 0x32U, 0x0cU, 0x37U, 0x7cU, 0xe2U,
    0x6fU, 0x5cU, 0x8cU, 0x56U, 0xdcU, 0xdcU, 0x9aU, 0x89U, 0xe7U, 0xb6U, 0x41U, 0xbfU,
    0xd8U, 0xeaU, 0xbfU, 0xbbU, 0xeaU, 0xc8U, 0x66U, 0x54U
  };
  uint32_t t0;
  uint32_t cycles;
  uint8_t ok;

  memset(digest, 0, sizeof(digest));
  hash_configure(NULL, 0U);
  t0 = DWT->CYCCNT;
  ok = (HAL_HASHEx_SHA256_Start(&hhash, sha_big, SHA_BIG_BYTES, digest, 1000U) == HAL_OK) ? 1U : 0U;
  cycles = DWT->CYCCNT - t0;

  line->cycles = cycles;
  line->kbit_s = rate_kbit_s(SHA_BIG_BYTES, cycles);
  cryp_sha256_cycles = cycles;
  cryp_sha256_kbit_s = line->kbit_s;

  rpt_done(line, (uint8_t)((ok != 0U) && (memcmp(digest, ref, 32U) == 0)));
}

/* ---- RNG ----------------------------------------------------------------- */

#define RNG_SAMPLES   1024U
static RNG_HandleTypeDef hrng;
static uint32_t rng_buf[RNG_SAMPLES];

static void test_rng(void)
{
  report_line_t *line = rpt_new("rng 1024 words");
  uint32_t i;
  uint32_t t0;
  uint32_t cycles;
  uint32_t ones = 0U;
  uint32_t dup = 0U;
  uint32_t sr = 0U;
  uint32_t words_s;
  uint32_t ones_permille;
  uint8_t ok = 1U;

  memset(rng_buf, 0, sizeof(rng_buf));
  hrng.Instance = RNG;
  hrng.Init.ClockErrorDetection = RNG_CED_ENABLE;
  if (HAL_RNG_Init(&hrng) != HAL_OK)
  {
    ok = 0U;
  }

  t0 = DWT->CYCCNT;
  if (ok != 0U)
  {
    for (i = 0U; i < RNG_SAMPLES; i++)
    {
      if (HAL_RNG_GenerateRandomNumber(&hrng, &rng_buf[i]) != HAL_OK)
      {
        ok = 0U;
        break;
      }
    }
  }
  cycles = DWT->CYCCNT - t0;
  sr = RNG->SR;

  for (i = 0U; i < RNG_SAMPLES; i++)
  {
    uint32_t v = rng_buf[i];
    ones += (uint32_t)__builtin_popcount(v);
    if ((i > 0U) && (v == rng_buf[i - 1U]))
    {
      dup++;
    }
  }
  ones_permille = (uint32_t)(((uint64_t)ones * 1000ULL) / ((uint64_t)RNG_SAMPLES * 32ULL));
  words_s = (cycles == 0U) ? 0U
                           : (uint32_t)(((uint64_t)RNG_SAMPLES * (uint64_t)cryp_core_clock) /
                                        (uint64_t)cycles);

  line->cycles = cycles;
  line->kbit_s = rate_kbit_s(RNG_SAMPLES * 4U, cycles);
  cryp_rng_cycles  = cycles;
  cryp_rng_words_s = words_s;

  if (ok != 0U)
  {
    /* Stuck generator: every word identical. Health flags: DRDY set, SEIS
       (seed error) and CEIS (clock error) clear. */
    if ((dup >= (RNG_SAMPLES / 2U)) ||
        ((sr & RNG_SR_DRDY) == 0U) ||
        ((sr & (RNG_SR_SEIS | RNG_SR_CEIS)) != 0U))
    {
      ok = 0U;
    }
  }

  (void)snprintf(line->extra, sizeof(line->extra),
                 "words/s=%u ones=%u.%u/1000 dup=%u sr=0x%x",
                 (unsigned)words_s, (unsigned)(ones_permille / 10U),
                 (unsigned)(ones_permille % 10U), (unsigned)dup, (unsigned)sr);
  rpt_done(line, ok);
}

/* -------------------------------------------------------------------------- */
/* suite / report / main                                                      */
/* -------------------------------------------------------------------------- */

static void print_report(void)
{
  uint32_t i;

  con_printf("\nCRYP probe git=%s opt=%s core=%u hclk=%u rngsel=%u runs=%u\n",
             PROBE_GIT, PROBE_OPT, (unsigned)cryp_core_clock,
             (unsigned)HAL_RCC_GetHCLKFreq(),
             (unsigned)((RCC->D2CCIP2R & RCC_D2CCIP2R_RNGSEL) >> RCC_D2CCIP2R_RNGSEL_Pos),
             (unsigned)cryp_runs);

  for (i = 0U; i < report_count; i++)
  {
    const report_line_t *l = &report[i];
    const char *verdict = (l->pass != 0U) ? "PASS" : "FAIL";

    if (l->kbit_s != 0U)
    {
      con_printf("[%2u] %-28s %-4s cyc=%-9u %u.%u Mbit/s  %s\n", (unsigned)(i + 1U), l->name,
                 verdict, (unsigned)l->cycles, (unsigned)(l->kbit_s / 1000U),
                 (unsigned)((l->kbit_s % 1000U) / 100U), l->extra);
    }
    else if (l->cycles != 0U)
    {
      con_printf("[%2u] %-28s %-4s cyc=%-9u %s\n", (unsigned)(i + 1U), l->name, verdict,
                 (unsigned)l->cycles, l->extra);
    }
    else
    {
      con_printf("[%2u] %-28s %-4s %s\n", (unsigned)(i + 1U), l->name, verdict, l->extra);
    }
  }

  con_printf("---- pass=%u fail=%u status=%s ----\n", (unsigned)report_pass,
             (unsigned)report_fail, (report_fail == 0U) ? "ALL PASS" : "FAILURES");
  con_printf("press r to re-run, any other key to re-print\n");
}

static void run_suite(void)
{
  static const uint8_t msg_abc[3] = {'a', 'b', 'c'};
  static const uint8_t msg_empty[1] = {0U};
  static const uint8_t sha256_abc[32] = {
    0xbaU, 0x78U, 0x16U, 0xbfU, 0x8fU, 0x01U, 0xcfU, 0xeaU,
    0x41U, 0x41U, 0x40U, 0xdeU, 0x5dU, 0xaeU, 0x22U, 0x23U,
    0xb0U, 0x03U, 0x61U, 0xa3U, 0x96U, 0x17U, 0x7aU, 0x9cU,
    0xb4U, 0x10U, 0xffU, 0x61U, 0xf2U, 0x00U, 0x15U, 0xadU
  };
  static const uint8_t sha256_empty[32] = {
    0xe3U, 0xb0U, 0xc4U, 0x42U, 0x98U, 0xfcU, 0x1cU, 0x14U,
    0x9aU, 0xfbU, 0xf4U, 0xc8U, 0x99U, 0x6fU, 0xb9U, 0x24U,
    0x27U, 0xaeU, 0x41U, 0xe4U, 0x64U, 0x9bU, 0x93U, 0x4cU,
    0xa4U, 0x95U, 0x99U, 0x1bU, 0x78U, 0x52U, 0xb8U, 0x55U
  };

  report_count = 0U;
  report_pass  = 0U;
  report_fail  = 0U;
  memset(report, 0, sizeof(report));

  fill_buffers();
  for (uint32_t i = 0U; i < SHA_BIG_BYTES; i++)
  {
    sha_big[i] = (uint8_t)i;
  }

  test_aes_ecb();
  test_gcm_kat("aes128-gcm KAT (word)", kat_key128, CRYP_KEYSIZE_128B, kat_ct128, kat_tag128);
  test_gcm_kat("aes256-gcm KAT (word)", kat_key256, CRYP_KEYSIZE_256B, kat_ct256, kat_tag256);
  test_gcm_tls_shape();
  test_gcm_encrypt_throughput();
  test_gcm_decrypt_throughput();
  test_ctr_throughput();
  test_sha256_kat("sha256(\"abc\") KAT", msg_abc, 3U, sha256_abc);
  test_sha256_kat("sha256(\"\") KAT", msg_empty, 0U, sha256_empty);
  test_sha1_abc();
  test_hmac_sha256();
  test_sha256_big();
  test_rng();

  cryp_runs++;
  cryp_pass_count = report_pass;
  cryp_fail_count = report_fail;
  cryp_status = report_fail;

  print_report();
}

int main(void)
{
  uint32_t led_tick;

  HAL_Init();
  SystemClock_Config();
  gpio_init();
  console_init();
  dwt_init();

  cryp_core_clock = (uint32_t)HAL_RCC_GetSysClockFreq();
  run_suite();

  led_tick = HAL_GetTick();
  for (;;)
  {
    uint8_t ch;

    if (HAL_UART_Receive(&huart3, &ch, 1U, 20U) == HAL_OK)
    {
      if ((ch == 'r') || (ch == 'R'))
      {
        run_suite();
      }
      else
      {
        print_report();
      }
    }

    if ((HAL_GetTick() - led_tick) >= 500U)
    {
      led_tick = HAL_GetTick();
      HAL_GPIO_TogglePin(LED1_GPIO_PORT, LED1_PIN);
    }
    HAL_GPIO_WritePin(LED3_GPIO_PORT, LED3_PIN,
                      (cryp_status != 0U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
  }
}

void Error_Handler(void)
{
  __disable_irq();
  for (;;) {}
}
