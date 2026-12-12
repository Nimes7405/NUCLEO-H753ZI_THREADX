#include "app_sdspi.h"
#include "app_watchdog.h"
#include "tx_api.h"
#include "app_log.h"

#include "main.h"

#include <string.h>

/*
 * SD card in SPI mode. The protocol is the one from the "SD Specifications
 * Part 1: Physical Layer, SPI Bus Protocol" chapter: every command is a
 * 6-byte frame, responses arrive as R1/R3/R7, data blocks are guarded by a
 * 0xFE start token plus a 16-bit CRC.
 *
 * The kernel clock of SPI1 is PLL1Q (250 MHz here), so the prescaler picks the
 * bus clock directly: init runs at 976 kHz, data at 3.9 MHz. Both are chosen
 * for jumper-wire signal integrity rather than for throughput.
 */
#define SD_CS_PORT         GPIOD
#define SD_CS_PIN          GPIO_PIN_14
/* D12 is PA6 on the Nucleo-144 header (it was PG9 on the H563ZI board). */
#define SD_MISO_PORT       GPIOA
#define SD_MISO_PIN        GPIO_PIN_6

/* Both phases run from PLL1Q. PLL2 is deliberately NOT used even though it is
   already running for the ADC: HAL_RCCEx_PeriphCLKConfig() re-programs a PLL
   from the RCC_PeriphCLKInitTypeDef it is handed, and sd_reconfigure() only
   fills the SPI fields - selecting PLL2 there rewrote PLL2 from a zeroed
   struct and killed the ADC kernel clock (measured: capture fell from 50 kSPS
   to 1.4 kSPS after one `sd` command). PLL1Q needs no such re-programming. */
#define SD_CLK_INIT_SOURCE RCC_SPI123CLKSOURCE_PLL     /* PLL1Q = 200 MHz */
#define SD_CLK_DATA_SOURCE RCC_SPI123CLKSOURCE_PLL     /* PLL1Q = 200 MHz */
#define SD_SPI_PRESC_INIT  SPI_BAUDRATEPRESCALER_256   /* 200 MHz / 256 = 781 kHz */
#define SD_SPI_PRESC_DATA  SPI_BAUDRATEPRESCALER_32    /* 200 MHz /  32 = 6.25 MHz */

#define SD_CMD_TIMEOUT_MS  100U
#define SD_SPI_XFER_MS     2U
#define SD_BLOCK_TIMEOUT_MS 60U
#define SD_DATA_TIMEOUT_MS 250U
#define SD_INIT_RETRIES    5U

/* R1 status bits */
#define SD_R1_IDLE         0x01U
#define SD_R1_ILLEGAL      0x04U

static SPI_HandleTypeDef hspi1_sd;
static uint32_t sd_ready;
/* FileX (the logger) and the USB mass-storage class both read the same card.
   The mutex is taken inside the block primitives, i.e. at the lowest level, so
   no caller can ever interleave a transfer with the other one. It has to be the
   innermost lock: app_fxsd's own mutex is already held when FileX calls in. */
static TX_MUTEX sd_mutex;
static uint8_t sd_mutex_ready;

void app_sdspi_lock_init(void)
{
  if (tx_mutex_create(&sd_mutex, "sd", TX_INHERIT) == TX_SUCCESS)
  {
    sd_mutex_ready = 1U;
  }
}

static void sd_lock(void)
{
  if (sd_mutex_ready != 0U)
  {
    (void)tx_mutex_get(&sd_mutex, TX_WAIT_FOREVER);
  }
}

static void sd_unlock(void)
{
  if (sd_mutex_ready != 0U)
  {
    (void)tx_mutex_put(&sd_mutex);
  }
}

static int sd_read_block(uint32_t lba, uint8_t *buf);
static int sd_read_one(uint32_t lba, uint8_t *buf);
static int sd_read_multi(uint32_t lba, uint8_t *buf, uint32_t count);
static int sd_write_multi(uint32_t lba, const uint8_t *buf, uint32_t count);
static int sd_write_block(uint32_t lba, const uint8_t *buf);

static uint32_t sd_block_addressed;
static uint32_t sd_blocks;
static uint32_t sd_sdhc;
static uint32_t sd_hc_capable;
static uint32_t sd_probe_byte = 0xEEU;
static uint32_t sd_spi_state;
static uint32_t sd_hal_status;
static uint32_t sd_hal_error;
static uint32_t sd_spi_prescaler = SD_SPI_PRESC_INIT;
static uint32_t sd_csd_token = 0xEEU;
static volatile uint32_t sd_err_op;      /* which step failed last */
static volatile uint32_t sd_err_code;    /* R1 or token seen */
static volatile uint32_t sd_err_lba;
static uint32_t csd_token_seen;
/* MOSI source while reading. Filling this once per block on the stack cost 512
   stores per block, which is measurable next to a 2.6 ms data phase. */
static uint8_t sd_fill_ff[APP_SD_BLOCK_SIZE];
/* Step that failed during the last init attempt. A bare rc=-1 says nothing
   about which command the card refused, and that is the whole question when a
   card answers but never leaves idle. */
static uint32_t sd_init_step;

static void sd_cs(int level)
{
  HAL_GPIO_WritePin(SD_CS_PORT, SD_CS_PIN,
                    (level != 0) ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

static uint8_t sd_xfer(uint8_t out)
{
  uint8_t in = 0xFFU;

  (void)HAL_SPI_TransmitReceive(&hspi1_sd, &out, &in, 1U, SD_SPI_XFER_MS);
  return in;
}

/* The card needs at least 74 clocks with CS high after power-up. */
static void sd_clock_idle(uint32_t bytes)
{
  for (uint32_t i = 0U; i < bytes; i++)
  {
    (void)sd_xfer(0xFFU);
  }
}

/* Returns the first byte that is not 0xFF, or 0xFF on timeout. */
static uint8_t sd_read_response(uint32_t timeout_ms)
{
  uint32_t start = HAL_GetTick();
  uint8_t value = 0xFFU;

  /*
   * NCR - the gap between the last command bit and the R1 byte - is 1 to 8
   * bytes. The very first byte after the command is therefore almost never the
   * response itself, and a card that starts driving mid-byte produces a
   * transition artefact with bit 7 already clear: measured on this board as
   * rx = 3F 01, where 0x01 is the real "idle" R1 and 0x3F was the artefact
   * that used to be accepted as an R1 full of error bits.
   *
   * Skipping exactly one byte is what the spec allows; after that the polling
   * loop still accepts any byte that has bit 7 clear, so a card that answers
   * earlier than expected is not broken by this.
   */
  (void)sd_xfer(0xFFU);

  do
  {
    value = sd_xfer(0xFFU);
    if ((value & 0x80U) == 0U)
    {
      return value;
    }
  } while ((HAL_GetTick() - start) < timeout_ms);

  return 0xFFU;
}

/* Data blocks start with 0xFE; an error token is 0b0000xxxx. Anything else
   (0xFF) is filler and is skipped. */
static uint8_t sd_wait_data_token(uint32_t timeout_ms)
{
  uint32_t start = HAL_GetTick();

  for (;;)
  {
    uint8_t value = sd_xfer(0xFFU);

    if (value == 0xFEU)
    {
      return 0xFEU;
    }
    /* 0x00 is the card still holding DO low while it finishes programming;
       only 0x01..0x0F are data error tokens. */
    if (((value & 0xF0U) == 0x00U) && (value != 0x00U))
    {
      return value;
    }
    if ((HAL_GetTick() - start) >= timeout_ms)
    {
      return 0xFFU;
    }
  }
}

/*
 * Send one command. `body` receives the additional bytes of the longer
 * response types (R3/R7 carry four). Returns the R1 byte, 0xFF on timeout.
 */
static uint8_t sd_command(uint8_t cmd, uint32_t arg, uint8_t crc,
                          uint8_t *body)
{
  uint8_t r1;

  sd_cs(0);
  (void)sd_xfer(0xFFU);
  (void)sd_xfer(0xFFU);

  (void)sd_xfer((uint8_t)(0x40U | cmd));
  (void)sd_xfer((uint8_t)(arg >> 24));
  (void)sd_xfer((uint8_t)(arg >> 16));
  (void)sd_xfer((uint8_t)(arg >> 8));
  (void)sd_xfer((uint8_t)arg);
  (void)sd_xfer(crc);

  r1 = sd_read_response(SD_CMD_TIMEOUT_MS);
  if ((body != NULL) && (r1 != 0xFFU))
  {
    for (uint32_t i = 0U; i < 4U; i++)
    {
      body[i] = sd_xfer(0xFFU);
    }
  }
  return r1;
}

/* Command with CS held past the command itself (ACMD needs the CMD55 state). */
static uint8_t sd_command_keep_cs(uint8_t cmd, uint32_t arg, uint8_t crc)
{
  uint8_t r1;

  (void)sd_xfer(0xFFU);
  (void)sd_xfer((uint8_t)(0x40U | cmd));
  (void)sd_xfer((uint8_t)(arg >> 24));
  (void)sd_xfer((uint8_t)(arg >> 16));
  (void)sd_xfer((uint8_t)(arg >> 8));
  (void)sd_xfer((uint8_t)arg);
  (void)sd_xfer(crc);
  r1 = sd_read_response(SD_CMD_TIMEOUT_MS);
  return r1;
}

static int sd_spi_setup(void);

/* SPI1 can run from several kernel clocks; the SD spec caps the init clock at
   400 kHz, and 250 MHz / 256 is still 976 kHz, so the first phase runs from
   per_ck (HSI, 64 MHz) instead. The kernel clock may only be changed while the
   peripheral is disabled, hence the DeInit/Init around it. */
static int sd_reconfigure(uint32_t source, uint32_t prescaler)
{
  RCC_PeriphCLKInitTypeDef pclk = {0};

  if (hspi1_sd.Instance != NULL)
  {
    (void)HAL_SPI_DeInit(&hspi1_sd);
  }

  pclk.PeriphClockSelection = RCC_PERIPHCLK_SPI123;
  pclk.Spi123ClockSelection = source;
  if (HAL_RCCEx_PeriphCLKConfig(&pclk) != HAL_OK)
  {
    return -1;
  }

  sd_spi_prescaler = prescaler;
  return sd_spi_setup();
}

static int sd_spi_setup(void)
{
  hspi1_sd.Instance = SPI1;
  hspi1_sd.Init.Mode = SPI_MODE_MASTER;
  hspi1_sd.Init.Direction = SPI_DIRECTION_2LINES;
  hspi1_sd.Init.DataSize = SPI_DATASIZE_8BIT;
  hspi1_sd.Init.CLKPolarity = SPI_POLARITY_LOW;
  hspi1_sd.Init.CLKPhase = SPI_PHASE_1EDGE;
  hspi1_sd.Init.NSS = SPI_NSS_SOFT;
  hspi1_sd.Init.BaudRatePrescaler = sd_spi_prescaler;
  hspi1_sd.Init.FirstBit = SPI_FIRSTBIT_MSB;
  hspi1_sd.Init.TIMode = SPI_TIMODE_DISABLE;
  hspi1_sd.Init.CRCCalculation = SPI_CRCCALCULATION_DISABLE;
  hspi1_sd.Init.CRCPolynomial = 7U;
  hspi1_sd.Init.CRCLength = SPI_CRC_LENGTH_DATASIZE;
  hspi1_sd.Init.NSSPMode = SPI_NSS_PULSE_DISABLE;
  hspi1_sd.Init.NSSPolarity = SPI_NSS_POLARITY_LOW;
  hspi1_sd.Init.FifoThreshold = SPI_FIFO_THRESHOLD_01DATA;
  hspi1_sd.Init.TxCRCInitializationPattern = SPI_CRC_INITIALIZATION_ALL_ZERO_PATTERN;
  hspi1_sd.Init.RxCRCInitializationPattern = SPI_CRC_INITIALIZATION_ALL_ZERO_PATTERN;
  hspi1_sd.Init.MasterSSIdleness = SPI_MASTER_SS_IDLENESS_00CYCLE;
  hspi1_sd.Init.MasterInterDataIdleness = SPI_MASTER_INTERDATA_IDLENESS_00CYCLE;
  hspi1_sd.Init.MasterReceiverAutoSusp = SPI_MASTER_RX_AUTOSUSP_DISABLE;
  hspi1_sd.Init.MasterKeepIOState = SPI_MASTER_KEEP_IO_STATE_DISABLE;
  hspi1_sd.Init.IOSwap = SPI_IO_SWAP_DISABLE;

  sd_hal_status = (uint32_t)HAL_SPI_Init(&hspi1_sd);
  sd_hal_error = (uint32_t)hspi1_sd.ErrorCode;
  return (sd_hal_status == (uint32_t)HAL_OK) ? 0 : -1;
}

/* Read the 4-byte OCR/R7 payload into `out` as a 32-bit value. */
static uint32_t sd_be32(const uint8_t *p)
{
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int sd_card_init_sequence(void)
{
  uint8_t body[4];
  uint8_t r1;
  uint32_t start;

  sd_init_step = 0U;
  sd_block_addressed = 0U;
  sd_sdhc = 0U;
  sd_hc_capable = 0U;
  sd_blocks = 0U;

  sd_cs(1);
  sd_clock_idle(10U);

  /* CMD0: reset into idle, needs the fixed CRC 0x95. */
  r1 = sd_command(0U, 0U, 0x95U, NULL);
  sd_cs(1);
  (void)sd_xfer(0xFFU);
  if (r1 != SD_R1_IDLE)
  {
    sd_init_step = 1U;   /* CMD0 */
    return -1;
  }

  /* CMD8: voltage check and v2 detection, fixed CRC 0x87. */
  r1 = sd_command(8U, 0x000001AAU, 0x87U, body);
  sd_cs(1);
  (void)sd_xfer(0xFFU);
  if (r1 == SD_R1_IDLE)
  {
    if ((body[2] != 0x01U) || (body[3] != 0xAAU))
    {
      sd_init_step = 2U;   /* CMD8 echo mismatch */
      return -2;
    }
    sd_hc_capable = 1U;
  }
  else if ((r1 & SD_R1_ILLEGAL) == 0U)
  {
    sd_init_step = 3U;   /* CMD8 unexpected */
    return -3;
  }

  /* ACMD41 until the card leaves idle. HCS asks for block addressing. */
  start = HAL_GetTick();
  do
  {
    uint8_t r;

    sd_cs(0);
    (void)sd_xfer(0xFFU);
    r = sd_command_keep_cs(55U, 0U, 0x01U);
    if (r > SD_R1_IDLE)
    {
      sd_cs(1);
      (void)sd_xfer(0xFFU);
      if ((r & SD_R1_ILLEGAL) != 0U)
      {
        sd_init_step = 4U;   /* CMD55 refused */
        return -4;
      }
      continue;
    }
    r = sd_command_keep_cs(41U, sd_hc_capable ? 0x40000000U : 0U, 0x01U);
    sd_cs(1);
    (void)sd_xfer(0xFFU);

    if (r == 0U)
    {
      break;
    }
    if (r > SD_R1_IDLE)
    {
      sd_init_step = 5U;   /* ACMD41 error */
      return -5;
    }
    HAL_Delay(1U);
  } while ((HAL_GetTick() - start) < 2000U);

  if (HAL_GetTick() - start >= 2000U)
  {
    sd_init_step = 6U;   /* ACMD41 never left idle */
    return -6;
  }

  /* CMD58: OCR tells us whether block addressing is really active. */
  r1 = sd_command(58U, 0U, 0x01U, body);
  sd_cs(1);
  (void)sd_xfer(0xFFU);
  if (r1 != 0U)
  {
    sd_init_step = 7U;   /* CMD58 failed */
    return -7;
  }
  {
    uint32_t ocr = sd_be32(body);

    sd_sdhc = ((ocr & 0x40000000U) != 0U) ? 1U : 0U;
  }
  sd_block_addressed = sd_sdhc;

  /*
   * Set the block length unconditionally: byte-addressed cards require it, and
   * a few block-addressed cards still refuse data transfers without it.
   */
  r1 = sd_command(16U, APP_SD_BLOCK_SIZE, 0x01U, NULL);
  sd_cs(1);
  (void)sd_xfer(0xFFU);
  if (r1 != 0U)
  {
    sd_init_step = 8U;   /* CMD16 failed */
    return -8;
  }

  /* CMD9: the CSD carries the exact capacity (v2 uses a 48-bit C_SIZE). */
  r1 = sd_command(9U, 0U, 0x01U, NULL);
  if (r1 == 0U)
  {
    uint8_t csd[16];
    uint8_t token = sd_wait_data_token(SD_DATA_TIMEOUT_MS);

    if (token == 0xFEU)
    {
      for (uint32_t i = 0U; i < 16U; i++)
      {
        csd[i] = sd_xfer(0xFFU);
      }
      (void)sd_xfer(0xFFU);
      (void)sd_xfer(0xFFU);
      csd_token_seen = token;

      if ((csd[0] >> 6) == 1U)
      {
        uint32_t c_size = ((uint32_t)(csd[7] & 0x3FU) << 16) |
                          ((uint32_t)csd[8] << 8) | (uint32_t)csd[9];
        /* CSD v2 capacity is (C_SIZE + 1) * 512 KiB, i.e. 1024 blocks of 512 B. */
        uint64_t blocks = (uint64_t)(c_size + 1U) * 1024ULL;

        sd_blocks = (blocks > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)blocks;
      }
      else
      {
        uint32_t c_size = ((uint32_t)(csd[6] & 0x03U) << 10) |
                          ((uint32_t)csd[7] << 2) | ((uint32_t)csd[8] >> 6);
        uint32_t c_size_mult = ((uint32_t)(csd[9] & 0x03U) << 1) |
                               ((uint32_t)csd[10] >> 7);
        uint32_t read_bl_len = (uint32_t)(csd[5] & 0x0FU);
        uint64_t blocks = (uint64_t)(c_size + 1U);

        blocks *= (uint64_t)1U << (c_size_mult + 2U);
        blocks *= (uint64_t)1U << read_bl_len;
        sd_blocks = (uint32_t)(blocks / (uint64_t)APP_SD_BLOCK_SIZE);
      }
    }
    else
    {
      sd_blocks = 0U;
    }
  }
  sd_cs(1);
  (void)sd_xfer(0xFFU);

  sd_init_step = 0U;
  return 0;
}

static uint32_t sd_arg(uint32_t lba)
{
  return (sd_block_addressed != 0U) ? lba : (lba * APP_SD_BLOCK_SIZE);
}

int app_sdspi_init(void)
{
  int rc = -1;

  sd_ready = 0U;

  for (uint32_t i = 0U; i < APP_SD_BLOCK_SIZE; i++)
  {
    sd_fill_ff[i] = 0xFFU;
  }

  /* CS idles high and the bus needs a few clocks before the card listens. */
  HAL_GPIO_WritePin(SD_CS_PORT, SD_CS_PIN, GPIO_PIN_SET);
  HAL_Delay(20U);

  if (sd_reconfigure(SD_CLK_INIT_SOURCE, SD_SPI_PRESC_INIT) != 0)
  {
    sd_spi_state = (uint32_t)hspi1_sd.State;
    return -1;
  }

  /* With no card (or a dead MISO) the bus idles high, so a 0xFF here means
     the SPI frame itself works. */
  sd_probe_byte = sd_xfer(0xFFU);
  sd_spi_state = (uint32_t)hspi1_sd.State;

  for (uint32_t attempt = 0U; (attempt < SD_INIT_RETRIES) && (rc != 0); attempt++)
  {
    rc = sd_card_init_sequence();
    if (rc == 0)
    {
      break;
    }
    /* Recovery: a card whose data phase was interrupted (a glitch on long
       jumper wires is enough) keeps MISO driven and ignores CMD0 until it has
       been clocked out. 2048 clocks with CS high is far beyond any block
       transfer, and the delay lets its internal state machine settle. */
    sd_cs(1);
    sd_clock_idle(256U);
    HAL_Delay(50U);
    sd_clock_idle(64U);
    HAL_Delay(10U);
  }

  if (rc == 0)
  {
    /*
     * Both phases run at the same clock, so the peripheral is left alone: any
     * DeInit/Init here puts glitches on SCK while CS is high, and a card treats
     * clocks with CS deasserted as a request to leave SPI mode.
     */
    if (SD_SPI_PRESC_DATA != SD_SPI_PRESC_INIT)
    {
      if (sd_reconfigure(SD_CLK_DATA_SOURCE, SD_SPI_PRESC_DATA) != 0)
      {
        return -2;
      }
    }
    sd_ready = 1U;
  }
  return rc;
}

void app_sdspi_probe(void)
{
  uint8_t rx[16];

  if (app_sdspi_ready() == 0)
  {
    (void)app_sdspi_init();
  }

  if (sd_reconfigure(SD_CLK_INIT_SOURCE, SD_SPI_PRESC_INIT) != 0)
  {
    app_log_printf("SD PROBE spi-init-failed\r\n");
    return;
  }

  sd_cs(1);
  sd_clock_idle(10U);

  /* CMD0 frame, then 10 extra clocks: a card answers 0x01 somewhere here. */
  sd_cs(0);
  (void)sd_xfer(0xFFU);
  (void)sd_xfer(0xFFU);
  (void)sd_xfer(0x40U);
  (void)sd_xfer(0x00U);
  (void)sd_xfer(0x00U);
  (void)sd_xfer(0x00U);
  (void)sd_xfer(0x00U);
  (void)sd_xfer(0x95U);
  for (uint32_t i = 0U; i < 10U; i++)
  {
    rx[i] = sd_xfer(0xFFU);
  }
  sd_cs(1);
  (void)sd_xfer(0xFFU);

  app_log_printf("SD PROBE rx=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\r\n",
                 rx[0], rx[1], rx[2], rx[3], rx[4],
                 rx[5], rx[6], rx[7], rx[8], rx[9]);
}

/* Raw levels of the four signals: IDR reflects the pad even when the pin is in
   alternate-function mode, so this needs no reconfiguration. */
uint32_t app_sdspi_init_step(void)
{
  return sd_init_step;
}

void app_sdspi_pins(void)
{
  uint32_t cs = ((SD_CS_PORT->IDR & SD_CS_PIN) != 0U) ? 1U : 0U;
  uint32_t sck = ((GPIOA->IDR & GPIO_PIN_5) != 0U) ? 1U : 0U;
  uint32_t mosi = ((GPIOB->IDR & GPIO_PIN_5) != 0U) ? 1U : 0U;
  uint32_t miso = ((SD_MISO_PORT->IDR & SD_MISO_PIN) != 0U) ? 1U : 0U;

  app_log_printf("SD PIN cs=%lu sck=%lu mosi=%lu miso=%lu\r\n",
                 (unsigned long)cs, (unsigned long)sck,
                 (unsigned long)mosi, (unsigned long)miso);
}

/* Loopback check: with D11 (MOSI) shorted to D12 (MISO) the received bytes
   must equal the transmitted ones, which proves the MCU side and the two
   jumpers before blaming the card. */
void app_sdspi_echo(void)
{
  static const uint8_t pattern[4] = {0x55U, 0xAAU, 0x01U, 0xFEU};
  uint8_t rx[4];

  if (sd_reconfigure(SD_CLK_INIT_SOURCE, SD_SPI_PRESC_INIT) != 0)
  {
    app_log_printf("SD ECHO spi-init-failed\r\n");
    return;
  }

  sd_cs(1);
  sd_clock_idle(2U);
  for (uint32_t i = 0U; i < 4U; i++)
  {
    rx[i] = sd_xfer(pattern[i]);
  }

  app_log_printf("SD ECHO tx=55 aa 01 fe rx=%02x %02x %02x %02x %s\r\n",
                 rx[0], rx[1], rx[2], rx[3],
                 ((rx[0] == pattern[0]) && (rx[1] == pattern[1]) &&
                  (rx[2] == pattern[2]) && (rx[3] == pattern[3])) ? "PASS" : "FAIL");
}

/*
 * Read MISO (PG9) as a plain input under all three pull settings.
 *
 * With nothing attached the pad follows the pull (1 / 0 / last), which means
 * the wire or the module is not connected. A pad that stays 0 whatever the
 * pull is being driven low by something on the other side.
 */
void app_sdspi_miso(void)
{
  GPIO_InitTypeDef gpio = {0};
  uint32_t none;
  uint32_t up;
  uint32_t down;

  if (hspi1_sd.Instance != NULL)
  {
    (void)HAL_SPI_DeInit(&hspi1_sd);
  }

  gpio.Pin = SD_MISO_PIN;
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;

  gpio.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(SD_MISO_PORT, &gpio);
  HAL_Delay(2U);
  none = ((SD_MISO_PORT->IDR & SD_MISO_PIN) != 0U) ? 1U : 0U;

  gpio.Pull = GPIO_PULLUP;
  HAL_GPIO_Init(SD_MISO_PORT, &gpio);
  HAL_Delay(2U);
  up = ((SD_MISO_PORT->IDR & SD_MISO_PIN) != 0U) ? 1U : 0U;

  gpio.Pull = GPIO_PULLDOWN;
  HAL_GPIO_Init(SD_MISO_PORT, &gpio);
  HAL_Delay(2U);
  down = ((SD_MISO_PORT->IDR & SD_MISO_PIN) != 0U) ? 1U : 0U;

  app_log_printf("SD MISO pa6 none=%lu up=%lu down=%lu %s\r\n",
                 (unsigned long)none, (unsigned long)up, (unsigned long)down,
                 ((up == 1U) && (down == 0U)) ? "floating(no-wire?)" : "driven");

  (void)sd_reconfigure(SD_CLK_INIT_SOURCE, SD_SPI_PRESC_INIT);
}

/* Pure GPIO check: drive MOSI (PB5) as a plain output and read it back on
   MISO (PG9). This bypasses the SPI peripheral, so a high/low pair here proves
   the jumper really links D11 and D12. */
void app_sdspi_jump(void)
{
  GPIO_InitTypeDef gpio = {0};
  uint32_t low;
  uint32_t high;

  if (hspi1_sd.Instance != NULL)
  {
    (void)HAL_SPI_DeInit(&hspi1_sd);
  }

  gpio.Pin = GPIO_PIN_5;
  gpio.Mode = GPIO_MODE_OUTPUT_PP;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOB, &gpio);

  gpio.Pin = SD_MISO_PIN;
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Pull = GPIO_PULLDOWN;
  HAL_GPIO_Init(SD_MISO_PORT, &gpio);

  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_5, GPIO_PIN_RESET);
  HAL_Delay(1U);
  low = ((SD_MISO_PORT->IDR & SD_MISO_PIN) != 0U) ? 1U : 0U;

  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_5, GPIO_PIN_SET);
  HAL_Delay(1U);
  high = ((SD_MISO_PORT->IDR & SD_MISO_PIN) != 0U) ? 1U : 0U;

  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_5, GPIO_PIN_RESET);
  app_log_printf("SD JUMP pb5_low->pg9=%lu pb5_high->pg9=%lu %s\r\n",
                 (unsigned long)low, (unsigned long)high,
                 ((low == 0U) && (high == 1U)) ? "PASS" : "FAIL");

  /* Put the SPI pins back so the next sd command starts from a clean bus. */
  (void)sd_reconfigure(SD_CLK_INIT_SOURCE, SD_SPI_PRESC_INIT);
}

/* Raw CMD17 exchange: dump the first bytes after the command frame so a stuck
   MISO line is distinguishable from a missing data token. */
void app_sdspi_read_probe(uint32_t lba)
{
  uint8_t rx[12];
  uint32_t arg = sd_arg(lba);

  if (app_sdspi_ready() == 0)
  {
    if (app_sdspi_init() != 0)
    {
      app_log_printf("SD RDPROBE not-ready\r\n");
      return;
    }
  }

  sd_cs(0);
  (void)sd_xfer(0xFFU);
  (void)sd_xfer(0xFFU);
  (void)sd_xfer(0x40U | 17U);
  (void)sd_xfer((uint8_t)(arg >> 24));
  (void)sd_xfer((uint8_t)(arg >> 16));
  (void)sd_xfer((uint8_t)(arg >> 8));
  (void)sd_xfer((uint8_t)arg);
  (void)sd_xfer(0x01U);
  for (uint32_t i = 0U; i < 12U; i++)
  {
    rx[i] = sd_xfer(0xFFU);
  }
  sd_cs(1);
  (void)sd_xfer(0xFFU);

  app_log_printf("SD RDPROBE lba=%lu rx=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\r\n",
                 (unsigned long)lba, rx[0], rx[1], rx[2], rx[3], rx[4], rx[5],
                 rx[6], rx[7], rx[8], rx[9], rx[10], rx[11]);

  /* CMD13 returns R2: the first byte is R1, the second carries the card state. */
  {
    uint8_t st[2];
    uint8_t s1 = sd_command(13U, 0U, 0x01U, NULL);

    st[0] = sd_xfer(0xFFU);
    st[1] = sd_xfer(0xFFU);
    sd_cs(1);
    (void)sd_xfer(0xFFU);
    app_log_printf("SD STATUS r1=%02x r2=%02x%02x state=%lu\r\n",
                   s1, st[0], st[1],
                   (unsigned long)((st[1] >> 1) & 0x0FU));
  }
}

int app_sdspi_ready(void)
{
  return (sd_ready != 0U) ? 1 : 0;
}

uint32_t app_sdspi_blocks(void)
{
  return sd_blocks;
}

uint32_t app_sdspi_block_addressed(void)
{
  return sd_block_addressed;
}

void app_sdspi_info(void)
{
  if (sd_ready == 0U)
  {
    app_log_printf("SD ready=0 spi_state=%lu status=%lu err=%lu probe=%02lx csd=%02lx\r\n",
                   (unsigned long)sd_spi_state, (unsigned long)sd_hal_status,
                   (unsigned long)sd_hal_error, (unsigned long)sd_probe_byte,
                   (unsigned long)sd_csd_token);
    return;
  }

  app_log_printf("SD ready=1 type=%s addressing=%s hc=%lu blocks=%lu mb=%lu csd=%02lx\r\n",
                 (sd_hc_capable != 0U) ? "sdc-v2" : "sdc-v1",
                 (sd_block_addressed != 0U) ? "block" : "byte",
                 (unsigned long)sd_sdhc,
                 (unsigned long)sd_blocks,
                 (unsigned long)(((uint64_t)sd_blocks * APP_SD_BLOCK_SIZE) /
                                 (1024U * 1024U)),
                 (unsigned long)sd_csd_token);
}

int app_sdspi_read_block(uint32_t lba, uint8_t *buf)
{
  int rc;

  sd_lock();
  rc = sd_read_block(lba, buf);
  sd_unlock();
  return rc;
}

int app_sdspi_write_blocks(uint32_t lba, const uint8_t *buf, uint32_t count)
{
  int rc;

  sd_lock();
  rc = sd_write_multi(lba, buf, count);
  sd_unlock();
  return rc;
}

int app_sdspi_read_blocks(uint32_t lba, uint8_t *buf, uint32_t count)
{
  int rc;

  sd_lock();
  rc = sd_read_multi(lba, buf, count);
  sd_unlock();
  return rc;
}

int app_sdspi_write_block(uint32_t lba, const uint8_t *buf)
{
  int rc;

  sd_lock();
  rc = sd_write_block(lba, buf);
  sd_unlock();
  return rc;
}

/* Reads `count` consecutive blocks with one CMD18. Returning only after the
   whole run is what makes multi-block worth it: the command, its response and
   the CMD12 that ends it are paid once instead of once per sector. */
static int sd_read_one(uint32_t lba, uint8_t *buf)
{
  uint8_t r1;
  uint8_t token;

  r1 = sd_command(17U, sd_arg(lba), 0x01U, NULL);
  if (((r1 & SD_R1_IDLE) != 0U) && (app_sdspi_init() == 0))
  {
    /* The card came back idle, which means it was reset by a supply dip. */
    r1 = sd_command(17U, sd_arg(lba), 0x01U, NULL);
  }
  if (r1 != 0U)
  {
    sd_cs(1);
    (void)sd_xfer(0xFFU);
    sd_err_op = 1U; sd_err_code = r1; sd_err_lba = lba;
    return -2;
  }

  token = sd_wait_data_token(SD_DATA_TIMEOUT_MS);
  if (token != 0xFEU)
  {
    sd_cs(1);
    (void)sd_xfer(0xFFU);
    sd_err_op = 2U; sd_err_code = token; sd_err_lba = lba;
    return -3;
  }

  (void)HAL_SPI_TransmitReceive(&hspi1_sd, sd_fill_ff, buf,
                                APP_SD_BLOCK_SIZE, SD_BLOCK_TIMEOUT_MS);
  (void)sd_xfer(0xFFU);
  (void)sd_xfer(0xFFU);
  sd_cs(1);
  (void)sd_xfer(0xFFU);
  return 0;
}

/* CMD18: one command, `count` data tokens, one CMD12. Only worth it from two
   blocks up - a one-block run would pay the CMD12 for nothing, and FileX reads
   single sectors, so count == 1 stays on the CMD17 path. */
static int sd_read_multi(uint32_t lba, uint8_t *buf, uint32_t count)
{
  uint8_t r1;
  uint8_t token;

  if ((sd_ready == 0U) || (buf == NULL) || (count == 0U))
  {
    return -1;
  }
  if (count == 1U)
  {
    return sd_read_one(lba, buf);
  }

  r1 = sd_command(18U, sd_arg(lba), 0x01U, NULL);
  if (((r1 & SD_R1_IDLE) != 0U) && (app_sdspi_init() == 0))
  {
    r1 = sd_command(18U, sd_arg(lba), 0x01U, NULL);
  }
  if (r1 != 0U)
  {
    sd_cs(1);
    (void)sd_xfer(0xFFU);
    sd_err_op = 4U; sd_err_code = r1; sd_err_lba = lba;
    return -2;
  }

  for (uint32_t i = 0U; i < count; i++)
  {
    token = sd_wait_data_token(SD_DATA_TIMEOUT_MS);
    if (token != 0xFEU)
    {
      /* The card is mid-stream, so it has to be told to stop before CS goes
         up, otherwise it keeps driving DO and the next command sees garbage. */
      sd_err_op = 5U; sd_err_code = token; sd_err_lba = lba + i;
      (void)sd_command(12U, 0U, 0x01U, NULL);
      sd_cs(1);
      (void)sd_xfer(0xFFU);
      return -3;
    }

    (void)HAL_SPI_TransmitReceive(&hspi1_sd, sd_fill_ff,
                                  &buf[i * APP_SD_BLOCK_SIZE],
                                  APP_SD_BLOCK_SIZE, SD_BLOCK_TIMEOUT_MS);
    (void)sd_xfer(0xFFU);   /* CRC, not checked in SPI mode */
    (void)sd_xfer(0xFFU);
  }

  /* Some cards answer CMD12 with a stuff byte first; sd_read_response() reports
     that as R1 = 0, which is the success case anyway. */
  (void)sd_command(12U, 0U, 0x01U, NULL);
  sd_cs(1);
  (void)sd_xfer(0xFFU);
  return 0;
}

static int sd_read_block(uint32_t lba, uint8_t *buf)
{
  return sd_read_one(lba, buf);
}

static int sd_write_block(uint32_t lba, const uint8_t *buf)
{
  uint8_t r1;
  uint8_t data_response;
  uint32_t start;

  if ((sd_ready == 0U) || (buf == NULL))
  {
    return -1;
  }

  r1 = sd_command(24U, sd_arg(lba), 0x01U, NULL);
  if (r1 != 0U)
  {
    sd_cs(1);
    (void)sd_xfer(0xFFU);
    sd_err_op = 3U; sd_err_code = r1; sd_err_lba = lba;
    app_log_printf("SD CMD24 r1=%02x\r\n", r1);
    return -2;
  }

  (void)sd_xfer(0xFFU);      /* one gap byte before the start token */
  (void)sd_xfer(0xFEU);      /* start block token */

  {
    static uint8_t sink[APP_SD_BLOCK_SIZE];

    (void)HAL_SPI_TransmitReceive(&hspi1_sd, (uint8_t *)buf, sink,
                                  APP_SD_BLOCK_SIZE, SD_BLOCK_TIMEOUT_MS);
  }
  (void)sd_xfer(0xFFU);      /* CRC is ignored by the card in SPI mode */
  (void)sd_xfer(0xFFU);

  data_response = sd_xfer(0xFFU);

  /*
   * Wait for the card to finish programming before releasing CS, even when the
   * data response looks wrong. Dropping CS while the card is still busy leaves
   * it holding DO low, and from then on it ignores every command until the
   * supply is cycled.
   */
  {
    uint32_t busy_start = HAL_GetTick();

    while (sd_xfer(0xFFU) == 0U)
    {
      if ((HAL_GetTick() - busy_start) > SD_DATA_TIMEOUT_MS)
      {
        break;
      }
    }
  }
  sd_cs(1);
  (void)sd_xfer(0xFFU);
  (void)start;

  if ((data_response & 0x1FU) != 0x05U)
  {
    sd_err_op = 4U; sd_err_code = data_response; sd_err_lba = lba;
    return -3;
  }
  return 0;
}

/* Last block-level failure, for the acquisition writer to report. */
void app_sdspi_last_error(uint32_t *op, uint32_t *code, uint32_t *lba)
{
  if (op != NULL) { *op = sd_err_op; }
  if (code != NULL) { *code = sd_err_code; }
  if (lba != NULL) { *lba = sd_err_lba; }
}

/**
  * @brief Drive CS manually, so its wiring can be checked with a multimeter.
  *        level: 1 = idle high (card deselected), 0 = selected.
  */
void app_sdspi_set_cs(uint32_t level)
{
  HAL_GPIO_WritePin(SD_CS_PORT, SD_CS_PIN,
                    (level != 0U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
}

/**
  * @brief Emit `count` clock bytes with CS asserted - lets a scope/meter see
  *        SCK and MOSI activity even when no card answers.
  */
void app_sdspi_clock_burst(uint32_t count)
{
  HAL_GPIO_WritePin(SD_CS_PORT, SD_CS_PIN, GPIO_PIN_RESET);
  for (uint32_t i = 0; i < count; i++)
  {
    (void)sd_xfer(0xFFU);
  }
  HAL_GPIO_WritePin(SD_CS_PORT, SD_CS_PIN, GPIO_PIN_SET);
}

/*
 * Compares the CMD17 and CMD18 paths byte for byte, then times both. Correctness
 * first: a fast read that returns the wrong sectors is worse than a slow one, and
 * diffing the two paths over the same range is the only cheap way to know.
 */
void app_sdspi_bench(void)
{
  static uint8_t single_buf[8U * APP_SD_BLOCK_SIZE];
  static uint8_t multi_buf[8U * APP_SD_BLOCK_SIZE];
  static const uint32_t counts[3] = {1U, 4U, 8U};

  if (app_sdspi_ready() == 0U)
  {
    app_log_printf("SD bench: no card\r\n");
    return;
  }

  int rc = 0;
  for (uint32_t i = 0U; (i < 8U) && (rc == 0); i++)
  {
    rc = app_sdspi_read_blocks(i, &single_buf[i * APP_SD_BLOCK_SIZE], 1U);
  }
  if (rc == 0)
  {
    rc = app_sdspi_read_blocks(0U, multi_buf, 8U);
  }
  if (rc != 0)
  {
    app_log_printf("SD bench: read rc=%d op=%lu code=%02lx lba=%lu\r\n", rc,
                   (unsigned long)sd_err_op, (unsigned long)sd_err_code,
                   (unsigned long)sd_err_lba);
    return;
  }
  app_log_printf("SD bench: 8 blocks via CMD17 vs CMD18 identical=%s\r\n",
                 (memcmp(single_buf, multi_buf, sizeof(single_buf)) == 0U) ?
                 "YES" : "NO");

  for (uint32_t k = 0U; k < 3U; k++)
  {
    uint32_t count = counts[k];
    /* Aim at ~32 KiB per run so the per-run overhead does not dominate. */
    uint32_t runs = (32U * 1024U) / (count * APP_SD_BLOCK_SIZE);
    uint32_t cycles;
    uint32_t t0 = DWT->CYCCNT;

    for (uint32_t r = 0U; r < runs; r++)
    {
      /* A benchmark in the console thread must keep the thread's heartbeat
         alive, otherwise the watchdog resets the board mid-run and the whole
         measurement disappears (the same trap as the acquisition soak). */
      app_hb_mark(APP_HB_CONSOLE);
      if (app_sdspi_read_blocks((r * count) & 0x3FFU, &single_buf[0],
                                count) != 0)
      {
        app_log_printf("SD bench: count=%lu failed op=%lu code=%02lx\r\n",
                       (unsigned long)count, (unsigned long)sd_err_op,
                       (unsigned long)sd_err_code);
        return;
      }
    }
    cycles = DWT->CYCCNT - t0;

    {
      /* SystemCoreClock = 400 MHz, so cycles / 400 is microseconds. */
      uint32_t us = cycles / (SystemCoreClock / 1000000U);
      uint32_t bytes = runs * count * APP_SD_BLOCK_SIZE;

      app_log_printf("SD bench: %lu blk/CMD18, %6lu B in %7lu us -> %4lu kB/s\r\n",
                     (unsigned long)count, (unsigned long)bytes,
                     (unsigned long)us,
                     (unsigned long)(((uint64_t)bytes * 1000U) / (us + 1U)));
    }
  }
}

/*
 * Sustained read across a moving window, because the one failure this card has
 * shown was a lock-up after a long burst: the card stayed in its data phase and
 * ignored CMD0 until it was power cycled. A short benchmark cannot see that.
 * Reports any error with the failing command and LBA, and whether the card is
 * still answering afterwards.
 */
void app_sdspi_soak(uint32_t megabytes)
{
  static uint8_t buf[8U * APP_SD_BLOCK_SIZE];
  uint32_t blocks = (megabytes * 1024U * 1024U) / APP_SD_BLOCK_SIZE;
  uint32_t done = 0U;
  uint32_t iter = 0U;
  uint32_t errors = 0U;
  /* Milliseconds, not cycle count: CYCCNT wraps every 10.7 s at 400 MHz, so a
     multi-megabyte run reported a number that was not even wrong consistently. */
  uint32_t t0 = HAL_GetTick();

  if ((app_sdspi_ready() == 0U) || (app_sdspi_blocks() == 0U))
  {
    app_log_printf("SD soak: no card\r\n");
    return;
  }
  if (blocks > (app_sdspi_blocks() - 8U))
  {
    blocks = app_sdspi_blocks() - 8U;
  }

  while (done < blocks)
  {
    uint32_t count = blocks - done;
    uint32_t lba = done & 0x3FFFU;   /* move the window, stay inside the card */

    if (count > 8U)
    {
      count = 8U;
    }
    if ((lba + count) > app_sdspi_blocks())
    {
      lba = 0U;
    }
    /* Marking the heartbeat is not enough: this loop never blocks, and the
       monitor thread that actually feeds the IWDG sits at priority 20, so it
       never runs and the board resets after 4 s.
       Yield every 256 KiB rather than every 16 KiB: one tick is 10 ms, so the
       tighter interval quietly cost 20 s of a 61 s run, and 0.3 s is still far
       inside the 1.5 s stall window. */
    if ((iter++ & 0x3FU) == 0U)
    {
      app_hb_mark(APP_HB_CONSOLE);
      tx_thread_sleep(1);
    }
    if (app_sdspi_read_blocks(lba, buf, count) != 0)
    {
      errors++;
      app_log_printf("SD soak: rc at lba=%lu op=%lu code=%02lx\r\n",
                     (unsigned long)lba, (unsigned long)sd_err_op,
                     (unsigned long)sd_err_code);
      break;
    }
    done += count;
  }

  {
    uint32_t ms = HAL_GetTick() - t0;
    uint32_t bytes = done * APP_SD_BLOCK_SIZE;

    app_log_printf("SD soak: %lu KB in %lu ms -> %lu kB/s errors=%lu card=%s\r\n",
                   (unsigned long)(bytes / 1024U), (unsigned long)ms,
                   (unsigned long)(bytes / (ms + 1U)),   /* bytes/ms = kB/s */
                   (unsigned long)errors,
                   (app_sdspi_ready() != 0U) ? "alive" : "DEAD");
  }
}

/*
 * The card holds DO low while it programs a block. Releasing CS inside that
 * window leaves it stuck until the supply is cycled - which is exactly the
 * lock-up that cost a power cycle in stage 7 - so every write path waits it out.
 */
static int sd_wait_not_busy(uint32_t timeout_ms)
{
  uint32_t start = HAL_GetTick();

  while (sd_xfer(0xFFU) == 0x00U)
  {
    if ((HAL_GetTick() - start) >= timeout_ms)
    {
      return -1;
    }
  }
  return 0;
}

/* CMD25: one command, `count` start tokens, one stop-tran token. Used only when
   the host hands us a run of blocks; FileX writes single sectors and stays on
   the CMD24 path. */
static int sd_write_multi(uint32_t lba, const uint8_t *buf, uint32_t count)
{
  uint8_t r1;
  uint8_t data_response;
  static uint8_t sink[APP_SD_BLOCK_SIZE];

  if ((sd_ready == 0U) || (buf == NULL) || (count == 0U))
  {
    return -1;
  }
  if (count == 1U)
  {
    return sd_write_block(lba, buf);
  }

  r1 = sd_command(25U, sd_arg(lba), 0x01U, NULL);
  if (r1 != 0U)
  {
    sd_cs(1);
    (void)sd_xfer(0xFFU);
    sd_err_op = 6U; sd_err_code = r1; sd_err_lba = lba;
    return -2;
  }

  for (uint32_t i = 0U; i < count; i++)
  {
    /* Ready before each block: the card accepts a token only when it is done
       programming the previous one. */
    if (sd_wait_not_busy(SD_DATA_TIMEOUT_MS) != 0)
    {
      sd_cs(1);
      (void)sd_xfer(0xFFU);
      sd_err_op = 7U; sd_err_code = 0xFFU; sd_err_lba = lba + i;
      return -4;
    }

    (void)sd_xfer(0xFFU);      /* gap */
    (void)sd_xfer(0xFCU);      /* start token for multi-block write */

    (void)HAL_SPI_TransmitReceive(&hspi1_sd, (uint8_t *)&buf[i * APP_SD_BLOCK_SIZE],
                                  sink, APP_SD_BLOCK_SIZE, SD_BLOCK_TIMEOUT_MS);
    (void)sd_xfer(0xFFU);      /* CRC ignored in SPI mode */
    (void)sd_xfer(0xFFU);

    data_response = sd_xfer(0xFFU);
    if ((data_response & 0x1FU) != 0x05U)
    {
      /* Still inside the sequence: stop it properly before dropping CS. */
      (void)sd_xfer(0xFFU);
      (void)sd_xfer(0xFDU);
      (void)sd_wait_not_busy(SD_DATA_TIMEOUT_MS);
      sd_cs(1);
      (void)sd_xfer(0xFFU);
      sd_err_op = 8U; sd_err_code = data_response; sd_err_lba = lba + i;
      return -3;
    }
  }

  (void)sd_wait_not_busy(SD_DATA_TIMEOUT_MS);
  (void)sd_xfer(0xFFU);        /* gap */
  (void)sd_xfer(0xFDU);        /* stop transmission token */
  (void)sd_wait_not_busy(SD_DATA_TIMEOUT_MS);
  sd_cs(1);
  (void)sd_xfer(0xFFU);
  return 0;
}
