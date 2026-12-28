/**
  ******************************************************************************
  * @file    Core/Src/app_acq.c
  * @brief   TIM3 -> ADC1 -> DMA1 capture, windowed and logged as CSV.
  *
  *   Ported from the NUCLEO-H563ZI data logger. What had to change for the H7:
  *     - GPDMA1 list nodes with TrustZone attributes -> plain DMA1 stream in
  *       circular mode (the H7 has neither the list API nor TrustZone)
  *     - a 36 MHz ADC kernel clock from PLL2P, 16-bit, 64.5 cycles sampling
  *     - window records, CSV layout, rotation and drop counters are unchanged
  *       so the two projects stay comparable
  *
  *   Two traps found while building the acquisition probe are honoured here:
  *     - ADC_REGULAR_RANK_x are encoded constants, never i+1
  *     - window accumulators reset once per window, not once per frame
  ******************************************************************************
  */

#include "app_acq.h"
#include "app_rtc.h"
#include "app_watchdog.h"
#include "app_fxdisk.h"
#include "app_fxsd.h"
#include "app_sdspi.h"
#include "app_log.h"
#include "main.h"

#include <stdio.h>
#include <string.h>

#define ACQ_DMA_FRAMES      256U
#define ACQ_HALF_SAMPLES    (ACQ_DMA_FRAMES * APP_ACQ_CH_MAX)
#define ACQ_RING_SAMPLES    8192U
#define ACQ_QUEUE_DEPTH     32U
#define ACQ_LINE_MAX        200U
#define ACQ_NAME_LEN        24U
/* Queue messages are record pointers; ThreadX counts message_size in ULONGs. */
#define QMSG_WORDS          (sizeof(void *) / sizeof(ULONG))

/* TIM3 kernel clock is 2 x PCLK1 = 200 MHz on this clock tree. */
#define ACQ_TIM_CLK_HZ      200000000UL

typedef char acq_ring_pow2_check[(ACQ_RING_SAMPLES & (ACQ_RING_SAMPLES - 1U)) == 0U ? 1 : -1];

/* Not static: DMA1_Stream1_IRQHandler() needs the handle. */
DMA_HandleTypeDef hdma_adc1;

static ADC_HandleTypeDef hadc1;
static ADC_HandleTypeDef hadc2;      /* loopback monitor, independent of ADC1 */
static ADC_HandleTypeDef hadc3;      /* internal channels: VREFINT, TS, VBAT/4 */
static TIM_HandleTypeDef htim3;
static DAC_HandleTypeDef hdac1;

static uint16_t acq_dma_buf[2U * ACQ_HALF_SAMPLES]
    __attribute__((section(".dma_buffer"), aligned(32)));

static volatile uint16_t acq_ring[ACQ_RING_SAMPLES];
static volatile uint32_t acq_ring_head;
static volatile uint32_t acq_ring_tail;
static volatile uint32_t acq_ring_drops;

/* Records travel through a single-producer/single-consumer ring: the sampler
   writes at `rec_head`, the writer drains at `rec_tail`. No ThreadX IPC is
   involved, so a full ring costs one drop counter and nothing else. Depth is
   a power of two so the indices can be masked. */
static acq_record_t rec_ring[ACQ_QUEUE_DEPTH];
static volatile uint32_t rec_head;
static volatile uint32_t rec_tail;

static volatile uint32_t acq_running;
static volatile uint32_t acq_samples;
static volatile uint32_t acq_tim_triggers;
static uint32_t acq_windows;
static uint32_t acq_files;
static uint32_t acq_media_errors;
static uint32_t acq_free_fail;
volatile uint32_t acq_dbg_writer_loops;
volatile uint32_t acq_dbg_writer_recv;
volatile uint32_t acq_dbg_writer_open_fail;
volatile uint32_t acq_dbg_writer_write_fail;
static uint32_t acq_full_fail;
static uint32_t acq_file_index;
static uint32_t acq_rate_hz;
static int acq_log_open;
static uint32_t wr_unflushed;

/* The writer targets one of two FileX volumes. Both expose the same log_*
   shape, so capture code never needs to know which one it is. */
typedef struct
{
  const char *name;
  int  (*lock)(void);
  int  (*unlock)(void);
  int  (*log_open)(const char *name);
  int  (*log_write)(const void *data, uint32_t len);
  int  (*log_close)(void);
  int  (*log_flush)(void);
  int  (*log_size)(uint32_t *size);
} acq_medium_t;

static const acq_medium_t med_ram = {
    "ram", app_fxdisk_lock, app_fxdisk_unlock,
    app_fxdisk_log_open, app_fxdisk_log_write, app_fxdisk_log_close,
    app_fxdisk_log_flush, app_fxdisk_log_size};

static const acq_medium_t med_sd = {
    "sd", app_fxsd_lock, app_fxsd_unlock,
    app_fxsd_log_open, app_fxsd_log_write, app_fxsd_log_close,
    app_fxsd_log_flush, app_fxsd_log_size};

static const acq_medium_t *acq_medium = &med_ram;
static char acq_current[ACQ_NAME_LEN];

static uint32_t win_frames;
static uint16_t win_min[APP_ACQ_CH_MAX];
static uint16_t win_max[APP_ACQ_CH_MAX];
static uint32_t win_sum[APP_ACQ_CH_MAX];
static uint32_t frame_pos;

static void acq_dma_config(void);
static void acq_adc1_config(void);
static void acq_adc2_config(void);
static void acq_adc3_config(void);
static void acq_tim3_config(void);
static void acq_dac_config(void);
static void acq_win_reset(void);
static void acq_ingest(const uint16_t *src, uint32_t count);

/* ---- interrupt side ------------------------------------------------------ */

void app_acq_dma_event(int first_half)
{
  const uint16_t *src = first_half ? &acq_dma_buf[0]
                                   : &acq_dma_buf[ACQ_HALF_SAMPLES];
  acq_ingest(src, ACQ_HALF_SAMPLES);
}

void app_acq_tim_event(void)
{
  acq_tim_triggers++;
}

void app_acq_irq_handler(void)
{
  HAL_TIM_IRQHandler(&htim3);
}

static void acq_ingest(const uint16_t *src, uint32_t count)
{
  for (uint32_t i = 0; i < count; i++)
  {
    uint32_t next = (acq_ring_head + 1U) & (ACQ_RING_SAMPLES - 1U);
    if (next == acq_ring_tail)
    {
      acq_ring_drops++;
      return;
    }
    acq_ring[acq_ring_head] = src[i];
    acq_ring_head = next;
  }
}

/* ---- sampler thread ------------------------------------------------------ */

static void acq_win_reset(void)
{
  for (uint32_t i = 0; i < APP_ACQ_CH_MAX; i++)
  {
    win_min[i] = 0xFFFFU;
    win_max[i] = 0U;
    win_sum[i] = 0U;
  }
}

void app_acq_sampler_entry(ULONG input)
{
  (void)input;

  for (;;)
  {
    app_hb_mark(APP_HB_SAMPLER);

    while ((acq_running != 0U) && (acq_ring_tail != acq_ring_head))
    {
      uint16_t v = acq_ring[acq_ring_tail];
      acq_ring_tail = (acq_ring_tail + 1U) & (ACQ_RING_SAMPLES - 1U);
      acq_samples++;

      if (v < win_min[frame_pos]) { win_min[frame_pos] = v; }
      if (v > win_max[frame_pos]) { win_max[frame_pos] = v; }
      win_sum[frame_pos] += v;

      frame_pos++;
      if (frame_pos == APP_ACQ_CH_MAX)
      {
        frame_pos = 0U;
        win_frames++;

        if (win_frames >= APP_ACQ_WINDOW_FRAMES)
        {
          uint32_t next = (rec_head + 1U) & (ACQ_QUEUE_DEPTH - 1U);
          if (next != rec_tail)
          {
            acq_record_t *rec = &rec_ring[rec_head];

            rec->index = acq_windows;
            /* Stamp the window where it closed, not where it is written: the
               ring can hold a record for tens of milliseconds. epoch and ms
               come from the same RTC read, so epoch + ms/1000 is a continuous
               Unix UTC timestamp. */
            (void)app_rtc_timestamp(&rec->epoch, &rec->ms);
            rec->count = win_frames;
            rec->channels = APP_ACQ_CH_MAX;
            for (uint32_t i = 0; i < APP_ACQ_CH_MAX; i++)
            {
              rec->min[i] = win_min[i];
              rec->max[i] = win_max[i];
              rec->avg[i] = win_sum[i] / win_frames;
            }
            rec_head = next;
            acq_windows++;
          }
          else
          {
            acq_full_fail++;             /* writer is behind */
            acq_ring_drops++;
          }

          win_frames = 0U;
          acq_win_reset();
        }
      }
    }

    tx_thread_sleep(1);
  }
}

/* ---- writer thread ------------------------------------------------------- */

static int acq_open_next_file(void)
{
  char header[ACQ_LINE_MAX];
  int len;

  (void)acq_medium->log_close();
  acq_log_open = 0;

  /* Build the name first and only advance the index once the file really
     exists: a failed open used to burn a name per record, so a single mount
     problem produced LOG0000..LOG0055 and none of them usable. */
  snprintf(acq_current, sizeof(acq_current), "LOG%04lu.CSV",
           (unsigned long)acq_file_index);

  if (acq_medium->lock() != 0)
  {
    return -1;
  }

  if (acq_medium->log_open(acq_current) == 0)
  {
    acq_log_open = 1;
    char stamp[24];
    app_acq_house_t house;

    app_rtc_format(stamp, sizeof(stamp));
    /* Record the electrical conditions the file was captured under. They come
       from ADC3's internal channels, so a bare board always has them. */
    (void)app_acq_house_read(&house);
    len = snprintf(header, sizeof(header),
                   "#ACQ2 start=%s epoch=%lu ts=epoch_s,ms rate=%lu ch=%lu frame=%lu "
                   "vdda_mv=%lu temp_c=%d vbat_mv=%lu\r\n",
                   stamp,
                   (unsigned long)app_rtc_epoch(),
                   (unsigned long)acq_rate_hz,
                   (unsigned long)APP_ACQ_CH_MAX,
                   (unsigned long)APP_ACQ_WINDOW_FRAMES,
                   (unsigned long)house.vdda_mv,
                   house.temp_c,
                   (unsigned long)house.vbat_mv);
    if (len > 0)
    {
      (void)acq_medium->log_write(header, (uint32_t)len);
    }
    acq_file_index++;
    acq_files++;
    wr_unflushed = 0U;
  }

  (void)acq_medium->unlock();
  return acq_log_open ? 0 : -1;
}

void app_acq_writer_entry(ULONG input)
{
  (void)input;

  for (;;)
  {
    acq_dbg_writer_loops++;
    app_hb_mark(APP_HB_WRITER);

    if (rec_tail == rec_head)
    {
      tx_thread_sleep(1);
      continue;
    }

    acq_dbg_writer_recv++;
    acq_record_t *rec = &rec_ring[rec_tail];
    /* Advance only after the record is written: a slow medium then applies
       back-pressure through the ring instead of losing data silently. */

    char line[ACQ_LINE_MAX];
    uint32_t size = 0;
    int pos;

    if ((acq_log_open == 0) && (acq_open_next_file() != 0))
    {
      acq_dbg_writer_open_fail++;
      acq_media_errors++;
      goto done;
    }

    pos = snprintf(line, sizeof(line), "%lu,%lu,%lu,%lu,%lu",
                   (unsigned long)rec->epoch,
                   (unsigned long)rec->ms,
                   (unsigned long)rec->index,
                   (unsigned long)rec->count,
                   (unsigned long)rec->channels);
    for (uint32_t i = 0; (i < rec->channels) && (pos > 0) &&
                         ((size_t)pos < sizeof(line)); i++)
    {
      pos += snprintf(&line[pos], sizeof(line) - (size_t)pos, ",%lu,%lu,%lu",
                      (unsigned long)rec->min[i],
                      (unsigned long)rec->max[i],
                      (unsigned long)rec->avg[i]);
    }
    if ((pos > 0) && ((size_t)pos < sizeof(line)))
    {
      pos += snprintf(&line[pos], sizeof(line) - (size_t)pos, "\r\n");
    }
    if (pos <= 0)
    {
      goto done;
    }

    if (acq_medium->lock() != 0)
    {
      acq_media_errors++;
      goto done;
    }
    if (acq_medium->log_write(line, (uint32_t)pos) != 0)
    {
      acq_dbg_writer_write_fail++;
      acq_media_errors++;
      acq_log_open = 0;
    }
    else
    {
      wr_unflushed++;
      if (wr_unflushed >= APP_ACQ_FLUSH_ROWS)
      {
        wr_unflushed = 0U;
        (void)acq_medium->log_flush();
      }

      if ((acq_medium->log_size(&size) == 0) && (size >= APP_ACQ_FILE_MAX_BYTES))
      {
        (void)acq_medium->log_flush();
        (void)acq_medium->log_close();
        acq_log_open = 0;
        wr_unflushed = 0U;
      }
    }
    (void)acq_medium->unlock();

  done:
    rec_tail = (rec_tail + 1U) & (ACQ_QUEUE_DEPTH - 1U);
  }
}

/* ---- control ------------------------------------------------------------- */

/**
  * @brief ThreadX objects. Must run after the kernel is initialised, i.e. from
  *        tx_application_define(); tx_queue_create() before tx_kernel_enter()
  *        fails and leaves every later send looking like "queue full".
  */
void app_acq_thread_init(void)
{
  rec_head = 0U;
  rec_tail = 0U;
}

/**
  * @brief Peripheral configuration only - safe before the scheduler starts.
  */
void app_acq_system_init(void)
{
  acq_dma_config();
  acq_dac_config();
  acq_adc2_config();
  acq_adc3_config();
  acq_adc1_config();
  acq_tim3_config();

  acq_win_reset();
  acq_rate_hz = APP_ACQ_RATE_HZ;
}

int app_acq_start(void)
{
  if (acq_running != 0U)
  {
    return -1;
  }

  /* Recreate the whole chain on every start: an aborted run must never leave
     a stale DMA pointer or a half-programmed sequencer behind. */
  (void)HAL_ADC_Stop_DMA(&hadc1);
  (void)HAL_TIM_Base_Stop(&htim3);

  acq_adc1_config();
  acq_tim3_config();

  acq_ring_head = 0U;
  acq_ring_tail = 0U;
  acq_ring_drops = 0U;
  acq_samples = 0U;
  acq_tim_triggers = 0U;
  acq_windows = 0U;
  acq_free_fail = 0U;
  acq_full_fail = 0U;
  frame_pos = 0U;
  win_frames = 0U;
  acq_win_reset();

  acq_running = 1U;

  if (HAL_TIM_Base_Start_IT(&htim3) != HAL_OK)
  {
    acq_running = 0U;
    return -2;
  }
  if (HAL_ADC_Start_DMA(&hadc1, (uint32_t *)(uintptr_t)acq_dma_buf,
                        2U * ACQ_HALF_SAMPLES) != HAL_OK)
  {
    (void)HAL_TIM_Base_Stop(&htim3);
    acq_running = 0U;
    return -3;
  }
  return 0;
}

void app_acq_stop(void)
{
  if (acq_running == 0U)
  {
    return;
  }
  acq_running = 0U;
  (void)HAL_ADC_Stop_DMA(&hadc1);
  (void)HAL_TIM_Base_Stop(&htim3);

  if (acq_medium->lock() == 0)
  {
    (void)acq_medium->log_flush();
    (void)acq_medium->log_close();
    (void)acq_medium->unlock();
  }
  acq_log_open = 0;
}

int app_acq_running(void)
{
  return (acq_running != 0U) ? 1 : 0;
}

void app_acq_get_stats(app_acq_stats_t *out)
{
  out->windows = acq_windows;
  out->samples = acq_samples;
  out->drops = acq_ring_drops;
  out->files = acq_files;
  out->media_errors = acq_media_errors;
  out->rate_hz = acq_rate_hz;
  out->channels = APP_ACQ_CH_MAX;
  out->running = acq_running;
  out->tim_triggers = acq_tim_triggers;
}

void app_acq_queue_report(void)
{
  app_log_printf("ring: head=%lu tail=%lu depth=%lu\r\n",
                 (unsigned long)rec_head, (unsigned long)rec_tail,
                 (unsigned long)ACQ_QUEUE_DEPTH);
  app_log_printf("ring: free_fail=%lu full_fail=%lu wloops=%lu wrecv=%lu\r\n",
                 (unsigned long)acq_free_fail, (unsigned long)acq_full_fail,
                 (unsigned long)acq_dbg_writer_loops,
                 (unsigned long)acq_dbg_writer_recv);
}

/**
  * @brief Select where window records are logged. Refused while capturing.
  *        target 0 = RAM disk (LevelX NOR simulator), 1 = SPI microSD card.
  */
int app_acq_set_target(int target)
{
  if (acq_running != 0U)
  {
    return -1;
  }
  if (acq_log_open)
  {
    if (acq_medium->lock() == 0)
    {
      (void)acq_medium->log_close();
      (void)acq_medium->unlock();
    }
    acq_log_open = 0;
  }

  /* Commit the medium only after it has proved usable: a failed `medium 1`
     (no card) must leave the logger on the volume that still works.
     Note app_fxdisk_ready() returns 0 when the RAM disk is mounted. */
  if (target == 0)
  {
    if (app_fxdisk_ready() != 0)
    {
      return -2;
    }
    acq_medium = &med_ram;
    return 0;
  }

  if (target == 1)
  {
    if (app_sdspi_init() != 0)
    {
      return -3;                    /* no card / card not answering */
    }
    if (app_fxsd_mount() != 0)
    {
      return -4;
    }
    acq_medium = &med_sd;
    return 0;
  }

  return -5;
}

const char *app_acq_target_name(void)
{
  return acq_medium->name;
}

uint32_t app_acq_get_file_index(void)
{
  return acq_file_index;
}

void app_acq_set_file_index(uint32_t index)
{
  acq_file_index = index;
}

void app_acq_report(void)
{
  app_acq_stats_t st;
  uint32_t size = 0;

  app_acq_get_stats(&st);
  (void)acq_medium->log_size(&size);

  app_log_printf("ACQ run=%lu ch=%lu rate=%luHz windows=%lu samples=%lu\r\n",
                 (unsigned long)st.running, (unsigned long)st.channels,
                 (unsigned long)st.rate_hz, (unsigned long)st.windows,
                 (unsigned long)st.samples);
  app_log_printf("ACQ trig=%lu drops=%lu files=%lu media_err=%lu\r\n",
                 (unsigned long)st.tim_triggers, (unsigned long)st.drops,
                 (unsigned long)st.files, (unsigned long)st.media_errors);
  app_log_printf("ACQ free_fail=%lu full_fail=%lu wloops=%lu wrecv=%lu wopenfail=%lu wwritefail=%lu\r\n",
                 (unsigned long)acq_free_fail, (unsigned long)acq_full_fail,
                 (unsigned long)acq_dbg_writer_loops, (unsigned long)acq_dbg_writer_recv,
                 (unsigned long)acq_dbg_writer_open_fail,
                 (unsigned long)acq_dbg_writer_write_fail);
  if (acq_log_open)
  {
    app_log_printf("ACQ file=%s open=1 bytes=%lu\r\n",
                   acq_current, (unsigned long)size);
  }
  else
  {
    app_log_printf("ACQ file=%s open=0\r\n", acq_current[0] ? acq_current : "-");
  }
}

/* ---- known-signal helpers ------------------------------------------------ */

int app_acq_dac_set(uint32_t code)
{
  if (code > 4095U)
  {
    return -1;
  }
  return (HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, code)
          == HAL_OK) ? 0 : -2;
}

/**
  * @brief Polled single-channel read on ADC2, averaged over several samples.
  *
  *   Deliberately uses ADC2 and not ADC1: ADC1 is wired to the DMA ring, so
  *   reconfiguring its rank list here would corrupt a running capture. ADC1
  *   and ADC2 share the analog inputs, so every header pin is reachable.
  *   This is the path the H563ZI fault investigation used, and it is the only
  *   one that measures a channel without involving the DAC on the same pad.
  */
/**
  * @brief Polled read of the three on-board internal channels.
  *
  *   VREFINT, the temperature sensor and VBAT/4 are wired to ADC3 only on this
  *   device, and they need no external parts at all, which makes them the one
  *   source of measured, physical numbers a bare board can always provide.
  *   Polled on purpose: they change slowly, so they must not disturb ADC1's
  *   DMA ring.
  */
static int acq_adc3_sample(uint32_t channel, uint32_t *raw)
{
  ADC_ChannelConfTypeDef cfg = {0};

  cfg.Channel      = channel;
  cfg.Rank         = ADC_REGULAR_RANK_1;
  cfg.SamplingTime = ADC_SAMPLETIME_810CYCLES_5;
  cfg.SingleDiff   = ADC_SINGLE_ENDED;
  cfg.OffsetNumber = ADC_OFFSET_NONE;

  if (HAL_ADC_ConfigChannel(&hadc3, &cfg) != HAL_OK) { return -1; }
  if (HAL_ADC_Start(&hadc3) != HAL_OK)               { return -2; }
  if (HAL_ADC_PollForConversion(&hadc3, 10U) != HAL_OK)
  {
    (void)HAL_ADC_Stop(&hadc3);
    return -3;
  }
  *raw = HAL_ADC_GetValue(&hadc3);
  (void)HAL_ADC_Stop(&hadc3);
  return 0;
}

static void acq_adc3_config(void)
{
  hadc3.Instance                      = ADC3;
  hadc3.Init.ClockPrescaler           = ADC_CLOCK_ASYNC_DIV1;
  hadc3.Init.Resolution               = ADC_RESOLUTION_16B;
  hadc3.Init.ScanConvMode             = ADC_SCAN_DISABLE;
  hadc3.Init.EOCSelection             = ADC_EOC_SINGLE_CONV;
  hadc3.Init.LowPowerAutoWait         = DISABLE;
  hadc3.Init.ContinuousConvMode       = DISABLE;
  hadc3.Init.NbrOfConversion          = 1U;
  hadc3.Init.DiscontinuousConvMode    = DISABLE;
  hadc3.Init.ExternalTrigConv         = ADC_SOFTWARE_START;
  hadc3.Init.ExternalTrigConvEdge     = ADC_EXTERNALTRIGCONVEDGE_NONE;
  hadc3.Init.ConversionDataManagement = ADC_CONVERSIONDATA_DR;
  hadc3.Init.Overrun                  = ADC_OVR_DATA_OVERWRITTEN;
  hadc3.Init.LeftBitShift             = ADC_LEFTBITSHIFT_NONE;
  hadc3.Init.OversamplingMode         = DISABLE;
  hadc3.Init.Oversampling.Ratio       = 1U;
  if (HAL_ADC_Init(&hadc3) != HAL_OK) { Error_Handler(); }

  /* Same calibration as ADC2 (offset + linearity) so the internal channels are
     compared on equal terms with the loopback readings. */
  if (HAL_ADCEx_Calibration_Start(&hadc3, ADC_CALIB_OFFSET_LINEARITY,
                                  ADC_SINGLE_ENDED) != HAL_OK)
  {
    Error_Handler();
  }
}

int app_acq_house_read(app_acq_house_t *out)
{
  uint32_t vrefint = 0U;
  uint32_t ts = 0U;
  uint32_t vbat = 0U;

  if (out == NULL)
  {
    return -1;
  }
  out->vdda_mv = 0U;
  out->vbat_mv = 0U;
  out->temp_c = 0;

  if (acq_adc3_sample(ADC_CHANNEL_VREFINT, &vrefint) != 0)
  {
    return -2;
  }
  /* VREFINT is 1210 mV independent of VDDA, so VDDA = 65535 * 1210 / code. */
  if (vrefint != 0U)
  {
    out->vdda_mv = (uint32_t)((65535ULL * 1210ULL) / vrefint);
  }

  if (acq_adc3_sample(ADC_CHANNEL_TEMPSENSOR, &ts) == 0)
  {
    if (out->vdda_mv != 0U)
    {
      out->temp_c = (int)__HAL_ADC_CALC_TEMPERATURE(out->vdda_mv, ts,
                                                    ADC_RESOLUTION_16B);
    }
  }

  if (acq_adc3_sample(ADC_CHANNEL_VBAT, &vbat) == 0)
  {
    /* Divided by 4 on chip, so the pin voltage is code * VDDA / 65535 * 4. */
    if (out->vdda_mv != 0U)
    {
      out->vbat_mv = (uint32_t)(((uint64_t)vbat * out->vdda_mv * 4ULL) / 65535ULL);
    }
  }

  out->vrefint_raw = vrefint;
  out->ts_raw = ts;
  out->vbat_raw = vbat;
  return 0;
}

int app_acq_level_read(uint32_t channel, uint32_t *avg)
{
  ADC_ChannelConfTypeDef cfg = {0};
  uint32_t sum = 0U;

  cfg.Channel      = channel;
  cfg.Rank         = ADC_REGULAR_RANK_1;
  cfg.SamplingTime = ADC_SAMPLETIME_810CYCLES_5;
  cfg.SingleDiff   = ADC_SINGLE_ENDED;
  cfg.OffsetNumber = ADC_OFFSET_NONE;

  if (HAL_ADC_ConfigChannel(&hadc2, &cfg) != HAL_OK) { return -1; }

  /* ADC2 runs in single mode, so it stops itself after every conversion; each
     sample needs its own start. Polling a second time without restarting just
     times out, which is exactly how the first version of this failed. */
  for (uint32_t i = 0U; i < 8U; i++)
  {
    if (HAL_ADC_Start(&hadc2) != HAL_OK)               { return -2; }
    if (HAL_ADC_PollForConversion(&hadc2, 10U) != HAL_OK)
    {
      (void)HAL_ADC_Stop(&hadc2);
      return -3;
    }
    sum += HAL_ADC_GetValue(&hadc2);
    (void)HAL_ADC_Stop(&hadc2);
  }
  *avg = sum / 8U;
  return 0;
}

int app_acq_loopback_read(uint32_t *raw)
{
  ADC_ChannelConfTypeDef cfg = {0};

  cfg.Channel      = ADC_CHANNEL_18;      /* PA4 = DAC1_OUT1 */
  cfg.Rank         = ADC_REGULAR_RANK_1;
  cfg.SamplingTime = ADC_SAMPLETIME_810CYCLES_5;
  cfg.SingleDiff   = ADC_SINGLE_ENDED;
  cfg.OffsetNumber = ADC_OFFSET_NONE;

  if (HAL_ADC_ConfigChannel(&hadc2, &cfg) != HAL_OK) { return -1; }
  if (HAL_ADC_Start(&hadc2) != HAL_OK)               { return -2; }
  if (HAL_ADC_PollForConversion(&hadc2, 10U) != HAL_OK)
  {
    (void)HAL_ADC_Stop(&hadc2);
    return -3;
  }
  *raw = HAL_ADC_GetValue(&hadc2);
  (void)HAL_ADC_Stop(&hadc2);
  return 0;
}

/* ---- hardware configuration ---------------------------------------------- */

static void acq_dma_config(void)
{
  __HAL_RCC_DMA1_CLK_ENABLE();

  hdma_adc1.Instance                 = DMA1_Stream1;
  hdma_adc1.Init.Request             = DMA_REQUEST_ADC1;
  hdma_adc1.Init.Direction           = DMA_PERIPH_TO_MEMORY;
  hdma_adc1.Init.PeriphInc           = DMA_PINC_DISABLE;
  hdma_adc1.Init.MemInc              = DMA_MINC_ENABLE;
  hdma_adc1.Init.PeriphDataAlignment = DMA_PDATAALIGN_HALFWORD;
  hdma_adc1.Init.MemDataAlignment    = DMA_MDATAALIGN_HALFWORD;
  hdma_adc1.Init.Mode                = DMA_CIRCULAR;
  hdma_adc1.Init.Priority            = DMA_PRIORITY_HIGH;
  hdma_adc1.Init.FIFOMode            = DMA_FIFOMODE_DISABLE;
  if (HAL_DMA_Init(&hdma_adc1) != HAL_OK) { Error_Handler(); }

  __HAL_LINKDMA(&hadc1, DMA_Handle, hdma_adc1);

  HAL_NVIC_SetPriority(DMA1_Stream1_IRQn, 5U, 0U);
  HAL_NVIC_EnableIRQ(DMA1_Stream1_IRQn);
}

static void acq_adc1_config(void)
{
  static const uint32_t channels[APP_ACQ_CH_MAX] = {
      ADC_CHANNEL_15,   /* A0 PA3  */
      ADC_CHANNEL_10,   /* A1 PC0  */
      ADC_CHANNEL_13,   /* A2 PC3  */
      ADC_CHANNEL_5,    /* A3 PB1  */
  };
  /* Rank constants encode (SQRx offset | bit offset); i+1 silently corrupts
     the sequencer. See the acquisition-probe README. */
  static const uint32_t ranks[APP_ACQ_CH_MAX] = {
      ADC_REGULAR_RANK_1, ADC_REGULAR_RANK_2,
      ADC_REGULAR_RANK_3, ADC_REGULAR_RANK_4};
  ADC_ChannelConfTypeDef cfg = {0};

  hadc1.Instance                      = ADC1;
  hadc1.Init.ClockPrescaler           = ADC_CLOCK_ASYNC_DIV1;   /* 36 MHz */
  hadc1.Init.Resolution               = ADC_RESOLUTION_16B;
  hadc1.Init.ScanConvMode             = ADC_SCAN_ENABLE;
  hadc1.Init.EOCSelection             = ADC_EOC_SEQ_CONV;
  hadc1.Init.LowPowerAutoWait         = DISABLE;
  hadc1.Init.ContinuousConvMode       = DISABLE;
  hadc1.Init.NbrOfConversion          = APP_ACQ_CH_MAX;
  hadc1.Init.DiscontinuousConvMode    = DISABLE;
  hadc1.Init.ExternalTrigConv         = ADC_EXTERNALTRIG_T3_TRGO;
  hadc1.Init.ExternalTrigConvEdge     = ADC_EXTERNALTRIGCONVEDGE_RISING;
  hadc1.Init.ConversionDataManagement = ADC_CONVERSIONDATA_DMA_CIRCULAR;
  hadc1.Init.Overrun                  = ADC_OVR_DATA_OVERWRITTEN;
  hadc1.Init.LeftBitShift             = ADC_LEFTBITSHIFT_NONE;
  hadc1.Init.OversamplingMode         = DISABLE;
  if (HAL_ADC_Init(&hadc1) != HAL_OK) { Error_Handler(); }

  for (uint32_t i = 0; i < APP_ACQ_CH_MAX; i++)
  {
    cfg.Channel      = channels[i];
    cfg.Rank         = ranks[i];
    cfg.SamplingTime = ADC_SAMPLETIME_64CYCLES_5;
    cfg.SingleDiff   = ADC_SINGLE_ENDED;
    cfg.OffsetNumber = ADC_OFFSET_NONE;
    if (HAL_ADC_ConfigChannel(&hadc1, &cfg) != HAL_OK) { Error_Handler(); }
  }

  if (HAL_ADCEx_Calibration_Start(&hadc1, ADC_CALIB_OFFSET_LINEARITY,
                                  ADC_SINGLE_ENDED) != HAL_OK)
  {
    Error_Handler();
  }
}

static void acq_adc2_config(void)
{
  /* Independent instance used only for the DAC->ADC loopback check, so it
     never disturbs the acquisition chain on ADC1. */
  hadc2.Instance                      = ADC2;
  hadc2.Init.ClockPrescaler           = ADC_CLOCK_ASYNC_DIV1;
  hadc2.Init.Resolution               = ADC_RESOLUTION_16B;
  hadc2.Init.ScanConvMode             = ADC_SCAN_DISABLE;
  hadc2.Init.EOCSelection             = ADC_EOC_SINGLE_CONV;
  hadc2.Init.LowPowerAutoWait         = DISABLE;
  hadc2.Init.ContinuousConvMode       = DISABLE;
  hadc2.Init.NbrOfConversion          = 1U;
  hadc2.Init.DiscontinuousConvMode    = DISABLE;
  hadc2.Init.ExternalTrigConv         = ADC_SOFTWARE_START;
  hadc2.Init.ExternalTrigConvEdge     = ADC_EXTERNALTRIGCONVEDGE_NONE;
  hadc2.Init.ConversionDataManagement = ADC_CONVERSIONDATA_DR;
  hadc2.Init.Overrun                  = ADC_OVR_DATA_OVERWRITTEN;
  hadc2.Init.LeftBitShift             = ADC_LEFTBITSHIFT_NONE;
  hadc2.Init.OversamplingMode         = DISABLE;
  if (HAL_ADC_Init(&hadc2) != HAL_OK) { Error_Handler(); }

  if (HAL_ADCEx_Calibration_Start(&hadc2, ADC_CALIB_OFFSET_LINEARITY,
                                  ADC_SINGLE_ENDED) != HAL_OK)
  {
    Error_Handler();
  }
}

static void acq_tim3_config(void)
{
  TIM_MasterConfigTypeDef master = {0};

  htim3.Instance               = TIM3;
  htim3.Init.Prescaler         = (ACQ_TIM_CLK_HZ / 1000000UL) - 1UL;  /* 1 MHz */
  htim3.Init.CounterMode       = TIM_COUNTERMODE_UP;
  htim3.Init.Period            = (1000000UL / APP_ACQ_RATE_HZ) - 1UL; /* 10 kHz */
  htim3.Init.ClockDivision     = TIM_CLOCKDIVISION_DIV1;
  htim3.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim3) != HAL_OK) { Error_Handler(); }

  master.MasterOutputTrigger = TIM_TRGO_UPDATE;
  master.MasterSlaveMode     = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim3, &master) != HAL_OK)
  {
    Error_Handler();
  }

  HAL_NVIC_SetPriority(TIM3_IRQn, 5U, 0U);
  HAL_NVIC_EnableIRQ(TIM3_IRQn);
}

static void acq_dac_config(void)
{
  DAC_ChannelConfTypeDef cfg = {0};

  hdac1.Instance = DAC1;
  if (HAL_DAC_Init(&hdac1) != HAL_OK) { Error_Handler(); }

  cfg.DAC_SampleAndHold           = DAC_SAMPLEANDHOLD_DISABLE;
  cfg.DAC_Trigger                 = DAC_TRIGGER_NONE;
  cfg.DAC_OutputBuffer            = DAC_OUTPUTBUFFER_ENABLE;
  cfg.DAC_ConnectOnChipPeripheral = DAC_CHIPCONNECT_EXTERNAL;
  cfg.DAC_UserTrimming            = DAC_TRIMMING_FACTORY;
  if (HAL_DAC_ConfigChannel(&hdac1, &cfg, DAC_CHANNEL_1) != HAL_OK)
  {
    Error_Handler();
  }
  if (HAL_DAC_Start(&hdac1, DAC_CHANNEL_1) != HAL_OK) { Error_Handler(); }
  (void)HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, 2048U);
}
