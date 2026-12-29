/**
  ******************************************************************************
  * @file    Core/Src/app_acq.c
  * @brief   TIM3 -> ADC1 (4 ranks) -> DMA1 capture, 500-frame raw windows.
  *
  *   Carried over from Tx-Acq-FileLog with the same acquisition chain (TIM3
  *   TRGO at 10 kHz, ADC1 four ranks, DMA1 stream 1 circular, 8 K-sample
  *   ring) and the two traps that project documented:
  *     - ADC_REGULAR_RANK_x are encoded constants, never i+1
  *     - the ring is drained by a helper thread, not the DMA interrupt
  *
  *   What changes for the telemetry route: a window now carries the raw
  *   samples (500 x 4 x u16) instead of min/max/avg, and it is published on a
  *   ring in D2 SRAM that the UDP sender drains in place.
  ******************************************************************************
  */

#include "app_acq.h"
#include "app_config.h"
#include "app_rtc.h"
#include "app_watchdog.h"
#include "main.h"

/* 16 channels x 256 frames per DMA half, 4 ms of data per half. */
#define ACQ_DMA_FRAMES      256U
#define ACQ_HALF_SAMPLES    (ACQ_DMA_FRAMES * APP_ACQ_CH_MAX)
#define ACQ_RING_SAMPLES    8192U

/* TIM3 kernel clock is 2 x PCLK1 = 200 MHz on this clock tree. */
#define ACQ_TIM_CLK_HZ      200000000UL

typedef char acq_ring_pow2_check[(ACQ_RING_SAMPLES & (ACQ_RING_SAMPLES - 1U)) == 0U ? 1 : -1];
typedef char acq_winq_pow2_check[(APP_ACQ_WINDOW_QUEUE & (APP_ACQ_WINDOW_QUEUE - 1U)) == 0U ? 1 : -1];

/* Not static: DMA1_Stream1_IRQHandler() needs the handle. */
DMA_HandleTypeDef hdma_adc1;

static ADC_HandleTypeDef hadc1;
static TIM_HandleTypeDef htim3;

/* The DMA buffer deliberately sits in .bss: MPU_Config() marks the first
   128 KB of AXI SRAM non-cacheable, so the DMA1 writes and the CPU reads in
   app_acq_dma_event() agree without any cache maintenance. (Tx-Acq-FileLog
   used D2 SRAM because it ran with the D-cache off.) */
static uint16_t acq_dma_buf[2U * ACQ_HALF_SAMPLES];

/* CPU-only ring (written in the DMA ISR, read by the sampler thread; no DMA
   reaches it), so it lives in D2 SRAM and keeps .bss under the 128 KB
   non-cacheable AXI boundary for the NetXDuo pool and TCP sockets. */
static volatile uint16_t acq_ring[ACQ_RING_SAMPLES]
    __attribute__((section(".d2_cpu"), aligned(4)));
static volatile uint32_t acq_ring_head;
static volatile uint32_t acq_ring_tail;
static volatile uint32_t acq_ring_drops;

/* Windows live in D2 SRAM because 16 x 4 KB would not fit under the 128 KB
   non-cacheable AXI region alongside the NetXDuo .bss. Only the CPU touches
   them, so the default cacheable attribute is fine. The ring itself is the
   zero-copy hand-off: the sampler writes win_ring[win_head], the sender
   reads win_ring[win_tail] and then releases it. */
static app_acq_window_t win_ring[APP_ACQ_WINDOW_QUEUE]
    __attribute__((section(".telemetry"), aligned(4)));
static volatile uint32_t win_head;
static volatile uint32_t win_tail;
static uint32_t win_index;
static uint32_t win_queued;
static uint32_t win_drops;
static app_acq_window_t *win_cur;

static volatile uint32_t acq_running;
static volatile uint32_t acq_samples;
static volatile uint32_t acq_tim_triggers;
static uint32_t acq_windows;
static uint32_t acq_rate_hz;

static uint32_t win_frames;
static uint32_t frame_pos;

volatile uint32_t app_acq_window_wanted;

static void acq_dma_config(void);
static void acq_adc1_config(void);
static void acq_tim3_config(void);
static void acq_ingest(const uint16_t *src, uint32_t count);
static void acq_win_close(void);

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

static app_acq_window_t *win_open(void)
{
  uint32_t next;

  if (app_acq_window_wanted == 0U)
  {
    return NULL;
  }
  next = (win_head + 1U) & (APP_ACQ_WINDOW_QUEUE - 1U);
  if (next == win_tail)
  {
    win_drops++;                   /* sender is behind (or network is down) */
    return NULL;
  }
  return &win_ring[win_head];
}

static void acq_win_close(void)
{
  if (win_cur != NULL)
  {
    win_cur->index    = win_index;
    win_cur->epoch    = app_rtc_unix_epoch();
    win_cur->t_ms     = (uint32_t)((tx_time_get() * 1000UL) / TX_TIMER_TICKS_PER_SECOND);
    win_cur->frames   = (uint16_t)win_frames;
    win_cur->channels = APP_ACQ_CH_MAX;

    win_head = (win_head + 1U) & (APP_ACQ_WINDOW_QUEUE - 1U);
    win_index++;
    win_queued++;
    win_cur = NULL;
  }

  win_frames = 0U;
  frame_pos = 0U;
  acq_windows++;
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

      if ((frame_pos == 0U) && (win_frames == 0U))
      {
        /* first sample of a new window: claim a slot (or give up on it) */
        win_cur = win_open();
      }
      if (win_cur != NULL)
      {
        win_cur->samples[(win_frames * APP_ACQ_CH_MAX) + frame_pos] = v;
      }

      frame_pos++;
      if (frame_pos == APP_ACQ_CH_MAX)
      {
        frame_pos = 0U;
        win_frames++;
        if (win_frames >= APP_ACQ_WINDOW_FRAMES)
        {
          acq_win_close();
        }
      }
    }

    tx_thread_sleep(1);
  }
}

/* ---- consumer side (telemetry sender) ------------------------------------ */

const app_acq_window_t *app_acq_window_peek(void)
{
  if (win_tail == win_head)
  {
    return NULL;
  }
  return &win_ring[win_tail];
}

void app_acq_window_release(void)
{
  if (win_tail != win_head)
  {
    win_tail = (win_tail + 1U) & (APP_ACQ_WINDOW_QUEUE - 1U);
  }
}

/* ---- start / stop / stats ------------------------------------------------ */

void app_acq_thread_init(void)
{
  win_head = 0U;
  win_tail = 0U;
}

/**
  * @brief Peripheral configuration only - safe before the scheduler starts.
  */
void app_acq_system_init(void)
{
  acq_dma_config();
  acq_adc1_config();
  acq_tim3_config();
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
  win_head = 0U;
  win_tail = 0U;
  win_index = 0U;
  win_queued = 0U;
  win_drops = 0U;
  win_frames = 0U;
  frame_pos = 0U;
  win_cur = NULL;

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
}

int app_acq_running(void)
{
  return (acq_running != 0U) ? 1 : 0;
}

void app_acq_get_stats(app_acq_stats_t *out)
{
  out->windows = acq_windows;
  out->samples = acq_samples;
  out->samples_dropped = acq_ring_drops;
  out->windows_dropped = win_drops;
  out->windows_queued = win_queued;
  out->rate_hz = acq_rate_hz;
  out->channels = APP_ACQ_CH_MAX;
  out->running = acq_running;
  out->tim_triggers = acq_tim_triggers;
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
