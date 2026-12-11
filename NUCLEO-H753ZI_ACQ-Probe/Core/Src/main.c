/**
  ******************************************************************************
  * @file    Core/Src/main.c
  * @brief   STM32H753ZI acquisition-path probe: TIM3 -> ADC1 -> DMA1 -> ring.
  *
  *   This is stage 1 of porting the NUCLEO-H563ZI USB data logger. The H563ZI
  *   version drove the ADC from GPDMA1 channel lists with TrustZone
  *   attributes; the H7 has none of that (no GPDMA list API, no TrustZone) and
  *   instead pairs the ADC with a plain DMA1 stream in circular mode.
  *
  *   Chain under test:
  *
  *     TIM3 update  --TRGO-->  ADC1 scan of 5 ranks  --DMA1_Str1-->  half-buffers
  *                                                                      |
  *                                                     ISR copies half into
  *                                                     the interleaved ring
  *                                                                      |
  *                                                     main loop computes
  *                                                     per-channel statistics
  *
  *   Rank 5 is ADC1_INP18 = PA4, which DAC1_OUT1 also drives. Stepping the DAC
  *   therefore puts a *known* signal into the middle of a DMA stream, which is
  *   what makes the rate/stats/framing checks below meaningful instead of just
  *   "some numbers changed".
  ******************************************************************************
  */

#include "main.h"

/* ---- tunables ------------------------------------------------------------ */

#define ACQ_CH_COUNT        5U          /* A0,A1,A2,A3 + PA4 loopback */
#define ACQ_DMA_FRAMES      256U        /* frames per half-buffer      */
#define ACQ_HALF_SAMPLES    (ACQ_DMA_FRAMES * ACQ_CH_COUNT)
#define ACQ_RING_SAMPLES    8192U       /* power of two                */
#define ACQ_WINDOW_FRAMES   512U        /* statistics snapshot period  */
#define ACQ_LOOPBACK_CH     4U

/* TIM3 runs at 2 x PCLK1 = 200 MHz on this clock tree (APB1 is /2). */
#define ACQ_TIM_CLK_HZ      200000000UL
#define ACQ_RATE_HZ         10000UL

typedef char acq_ring_pow2_check[(ACQ_RING_SAMPLES & (ACQ_RING_SAMPLES - 1U)) == 0U ? 1 : -1];

static ADC_HandleTypeDef hadc1;
TIM_HandleTypeDef htim3;   /* also used by TIM3_IRQHandler */
DMA_HandleTypeDef hdma_adc1;   /* also used by DMA1_Stream1_IRQHandler */
static DAC_HandleTypeDef hdac1;

static void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_DAC_Init(void);
static void MX_ADC1_Init(void);
static void MX_TIM3_Init(void);
static void MX_DMA_Init(void);
static void acq_ingest(const uint16_t *src, uint32_t count);
static void acq_drain(void);
static void acq_win_reset(void);

/* ---- DMA half-buffers ---------------------------------------------------- */
/* Declared in .dma_buffer so they land in D2 SRAM at 0x3000_0000. */
static uint16_t acq_dma_buf[2U * ACQ_HALF_SAMPLES]
    __attribute__((section(".dma_buffer"), aligned(32)));

/* ---- interleaved ring ---------------------------------------------------- */
static volatile uint16_t acq_ring[ACQ_RING_SAMPLES];
static volatile uint32_t acq_ring_head;
static volatile uint32_t acq_ring_tail;
static volatile uint32_t acq_ring_drops;

/* ---- counters updated from interrupt context ----------------------------- */
volatile uint32_t acq_half_events   = 0;
volatile uint32_t acq_full_events   = 0;
volatile uint32_t acq_isr_samples   = 0;
volatile uint32_t acq_status        = 0;   /* 0 = start-up succeeded */

/* ---- statistics ---------------------------------------------------------- */
static uint32_t win_frames;
static uint16_t win_min[ACQ_CH_COUNT];
static uint16_t win_max[ACQ_CH_COUNT];
static uint32_t win_sum[ACQ_CH_COUNT];
static uint32_t frame_pos;

volatile uint32_t acq_samples_seen = 0;
volatile uint32_t acq_win_count    = 0;
volatile uint16_t acq_snap_min[ACQ_CH_COUNT];
volatile uint16_t acq_snap_max[ACQ_CH_COUNT];
volatile uint32_t acq_snap_avg[ACQ_CH_COUNT];   /* raw 16-bit codes */

/* ---- exact timing, measured with the DWT cycle counter ------------------- */
volatile uint32_t acq_half_cycles   = 0;  /* CPU cycles between two halves */
volatile uint32_t acq_total_cycles  = 0;  /* cycles summed across all ISRs */
volatile uint32_t acq_triggers      = 0;  /* TIM3 update events counted   */
volatile uint32_t acq_sample_rate   = 0;  /* samples/s, DWT-based          */
volatile uint32_t acq_frame_rate    = 0;  /* frames/s, DWT-based           */
volatile uint32_t acq_systick_load  = 0;  /* SysTick LOAD actually in use  */
volatile uint32_t acq_core_clock    = 0;

/* ---- DAC loopback sweep results ----------------------------------------- */
static const uint16_t acq_dac_codes[3] = {0U, 2048U, 4095U};
volatile uint16_t acq_dac_sweep[3] = {0U, 0U, 0U};
volatile uint32_t acq_dac_sweep_done = 0;

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();
  MX_DAC_Init();
  MX_DMA_Init();
  MX_ADC1_Init();
  MX_TIM3_Init();

  HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN, GPIO_PIN_RESET);

  /* DWT cycle counter: an exact CPU-cycle time base, independent of SysTick
     and of whatever the host thinks `sleep` means. */
  CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
  DWT->CYCCNT = 0U;
  DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;

  acq_systick_load = SysTick->LOAD + 1U;
  acq_core_clock   = SystemCoreClock;

  (void)HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, acq_dac_codes[0]);

  acq_win_reset();

  HAL_NVIC_SetPriority(TIM3_IRQn, 5U, 0U);
  HAL_NVIC_EnableIRQ(TIM3_IRQn);
  if (HAL_TIM_Base_Start_IT(&htim3) != HAL_OK) { acq_status = 1U; }
  if (HAL_ADC_Start_DMA(&hadc1, (uint32_t *)(uintptr_t)acq_dma_buf,
                        (2U * ACQ_HALF_SAMPLES)) != HAL_OK)
  {
    acq_status = 2U;
  }

  uint32_t sweep_phase = 0;
  uint32_t sweep_deadline = HAL_GetTick() + 400U;
  uint32_t rate_deadline  = HAL_GetTick() + 1000U;

  for (;;)
  {
    acq_drain();

    uint32_t now = HAL_GetTick();

    /* ---- step the DAC through 0 / mid / full and record rank 5 ---- */
    if ((sweep_phase < 3U) && ((int32_t)(now - sweep_deadline) >= 0))
    {
      acq_dac_sweep[sweep_phase] = (uint16_t)acq_snap_avg[ACQ_LOOPBACK_CH];
      sweep_phase++;
      if (sweep_phase < 3U)
      {
        (void)HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R,
                               acq_dac_codes[sweep_phase]);
      }
      else
      {
        /* Park mid-scale and leave it there. */
        (void)HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, 2048U);
        acq_dac_sweep_done = 1U;
      }
      sweep_deadline = now + 400U;
    }

    /* ---- measured rate: samples per second of real time ---------------
       acq_isr_samples is what the ADC actually delivered, acq_total_cycles is
       how long that took in CPU cycles - two counters that cannot drift. */
    if (acq_total_cycles != 0U)
    {
      uint64_t samples_per_s =
          ((uint64_t)acq_isr_samples * 400000000ULL) / acq_total_cycles;
      acq_sample_rate = (uint32_t)samples_per_s;
      acq_frame_rate  = (uint32_t)(samples_per_s / ACQ_CH_COUNT);
    }

    if ((int32_t)(now - rate_deadline) >= 0)
    {
      rate_deadline = now + 1000U;
      HAL_GPIO_TogglePin(LED1_GPIO_PORT, LED1_PIN);   /* heartbeat */
    }
  }
}

/* ---- interrupt side ------------------------------------------------------ */

/* Ground truth for the trigger rate: count the TIM3 update events that the ADC
   is supposed to be reacting to. */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM3) { acq_triggers++; }
}

static uint32_t last_half_cycle;
static uint32_t last_isr_cycle;

/* Accumulate the exact interval between DMA events using the cycle counter, so
   the measured rate never depends on SysTick or on the host's idea of time. */
static void acq_mark_time(void)
{
  uint32_t now_cycle = DWT->CYCCNT;
  if (last_isr_cycle != 0U)
  {
    acq_total_cycles += now_cycle - last_isr_cycle;
  }
  last_isr_cycle = now_cycle;
}

void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *hadc)
{
  if (hadc->Instance != ADC1) { return; }
  uint32_t now_cycle = DWT->CYCCNT;
  if (last_half_cycle != 0U)
  {
    acq_half_cycles = now_cycle - last_half_cycle;
  }
  last_half_cycle = now_cycle;
  acq_mark_time();
  acq_half_events++;
  acq_ingest(&acq_dma_buf[0], ACQ_HALF_SAMPLES);
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
  if (hadc->Instance != ADC1) { return; }
  acq_mark_time();
  acq_full_events++;
  acq_ingest(&acq_dma_buf[ACQ_HALF_SAMPLES], ACQ_HALF_SAMPLES);
}

void HAL_ADC_ErrorCallback(ADC_HandleTypeDef *hadc)
{
  if (hadc->Instance == ADC1) { acq_status = 3U; }
}

static void acq_ingest(const uint16_t *src, uint32_t count)
{
  for (uint32_t i = 0; i < count; i++)
  {
    uint32_t next = (acq_ring_head + 1U) & (ACQ_RING_SAMPLES - 1U);
    if (next == acq_ring_tail)
    {
      acq_ring_drops++;
      return;                     /* consumer too slow: drop the rest */
    }
    acq_ring[acq_ring_head] = src[i];
    acq_ring_head = next;
    acq_isr_samples++;
  }
}

/* ---- consumer side ------------------------------------------------------- */

/* Clears the window accumulators. Must run once per window, not once per
   frame: doing it per frame keeps only the last frame's samples in win_sum
   while win_frames keeps counting, which scales every average down by the
   window length. */
static void acq_win_reset(void)
{
  for (uint32_t i = 0; i < ACQ_CH_COUNT; i++)
  {
    win_min[i] = 0xFFFFU;
    win_max[i] = 0U;
    win_sum[i] = 0U;
  }
}

static void acq_drain(void)
{
  while (acq_ring_tail != acq_ring_head)
  {
    uint16_t v = acq_ring[acq_ring_tail];
    acq_ring_tail = (acq_ring_tail + 1U) & (ACQ_RING_SAMPLES - 1U);

    uint32_t ch = frame_pos;

    if (v < win_min[ch]) { win_min[ch] = v; }
    if (v > win_max[ch]) { win_max[ch] = v; }
    win_sum[ch] += v;

    frame_pos++;
    acq_samples_seen++;

    if (frame_pos == ACQ_CH_COUNT)
    {
      frame_pos = 0U;
      win_frames++;

      if (win_frames >= ACQ_WINDOW_FRAMES)
      {
        for (uint32_t i = 0; i < ACQ_CH_COUNT; i++)
        {
          acq_snap_min[i] = win_min[i];
          acq_snap_max[i] = win_max[i];
          acq_snap_avg[i] = win_sum[i] / win_frames;
        }
        acq_win_count++;
        win_frames = 0U;
        acq_win_reset();
      }
    }
  }
}

/* ---- start-up ------------------------------------------------------------ */

static void MX_DMA_Init(void)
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
  if (HAL_DMA_Init(&hdma_adc1) != HAL_OK) { acq_status = 4U; }

  __HAL_LINKDMA(&hadc1, DMA_Handle, hdma_adc1);

  HAL_NVIC_SetPriority(DMA1_Stream1_IRQn, 5U, 0U);
  HAL_NVIC_EnableIRQ(DMA1_Stream1_IRQn);
}

static void MX_ADC1_Init(void)
{
  ADC_ChannelConfTypeDef cfg = {0};
  static const uint32_t channels[ACQ_CH_COUNT] = {
      ADC_CHANNEL_15,   /* A0 PA3  */
      ADC_CHANNEL_10,   /* A1 PC0  */
      ADC_CHANNEL_13,   /* A2 PC3  */
      ADC_CHANNEL_5,    /* A3 PB1  */
      ADC_CHANNEL_18,   /* PA4, DAC loopback */
  };

  hadc1.Instance                      = ADC1;
  hadc1.Init.ClockPrescaler           = ADC_CLOCK_ASYNC_DIV1;   /* 36 MHz */
  hadc1.Init.Resolution               = ADC_RESOLUTION_16B;
  hadc1.Init.ScanConvMode             = ADC_SCAN_ENABLE;
  hadc1.Init.EOCSelection             = ADC_EOC_SEQ_CONV;
  hadc1.Init.LowPowerAutoWait         = DISABLE;
  hadc1.Init.ContinuousConvMode       = DISABLE;   /* one scan per TRGO */
  hadc1.Init.NbrOfConversion          = ACQ_CH_COUNT;
  hadc1.Init.DiscontinuousConvMode    = DISABLE;
  hadc1.Init.ExternalTrigConv         = ADC_EXTERNALTRIG_T3_TRGO;
  hadc1.Init.ExternalTrigConvEdge     = ADC_EXTERNALTRIGCONVEDGE_RISING;
  hadc1.Init.ConversionDataManagement = ADC_CONVERSIONDATA_DMA_CIRCULAR;
  hadc1.Init.Overrun                  = ADC_OVR_DATA_OVERWRITTEN;
  hadc1.Init.LeftBitShift             = ADC_LEFTBITSHIFT_NONE;
  hadc1.Init.OversamplingMode         = DISABLE;
  if (HAL_ADC_Init(&hadc1) != HAL_OK) { acq_status = 5U; }

  /* Rank constants encode (SQRx register offset | bit-field offset); they are
     not the numbers 1..5. Passing i+1 here makes the LL shift the channel
     number by 1..5 bits, which silently corrupts SQR1 - it still converts,
     just the wrong number of channels in the wrong order. Use them verbatim. */
  static const uint32_t ranks[ACQ_CH_COUNT] = {
      ADC_REGULAR_RANK_1, ADC_REGULAR_RANK_2, ADC_REGULAR_RANK_3,
      ADC_REGULAR_RANK_4, ADC_REGULAR_RANK_5};

  for (uint32_t i = 0; i < ACQ_CH_COUNT; i++)
  {
    cfg.Channel      = channels[i];
    cfg.Rank         = ranks[i];
    cfg.SamplingTime = ADC_SAMPLETIME_64CYCLES_5;
    cfg.SingleDiff   = ADC_SINGLE_ENDED;
    cfg.OffsetNumber = ADC_OFFSET_NONE;
    if (HAL_ADC_ConfigChannel(&hadc1, &cfg) != HAL_OK) { acq_status = 6U; }
  }
  /* Guard against the rank-encoding trap above: verify the sequence the
     hardware ended up with instead of trusting the write. */
  uint32_t sqr1 = hadc1.Instance->SQR1;
  if (((sqr1 & 0xFU) != (ACQ_CH_COUNT - 1U)) ||
      (((sqr1 >> 6U) & 0x1FU) != 15U) ||
      (((sqr1 >> 12U) & 0x1FU) != 10U) ||
      (((sqr1 >> 18U) & 0x1FU) != 13U) ||
      (((sqr1 >> 24U) & 0x1FU) != 5U) ||
      ((hadc1.Instance->SQR2 & 0x1FU) != 18U))
  {
    acq_status = 13U;
  }

  if (HAL_ADCEx_Calibration_Start(&hadc1, ADC_CALIB_OFFSET_LINEARITY,
                                  ADC_SINGLE_ENDED) != HAL_OK)
  {
    acq_status = 7U;
  }
}

static void MX_TIM3_Init(void)
{
  TIM_MasterConfigTypeDef master = {0};

  htim3.Instance               = TIM3;
  htim3.Init.Prescaler         = (ACQ_TIM_CLK_HZ / 1000000UL) - 1UL;  /* 1 MHz */
  htim3.Init.CounterMode       = TIM_COUNTERMODE_UP;
  htim3.Init.Period            = (1000000UL / ACQ_RATE_HZ) - 1UL;     /* 10 kHz */
  htim3.Init.ClockDivision     = TIM_CLOCKDIVISION_DIV1;
  htim3.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;
  if (HAL_TIM_Base_Init(&htim3) != HAL_OK) { acq_status = 8U; }

  master.MasterOutputTrigger = TIM_TRGO_UPDATE;
  master.MasterSlaveMode     = TIM_MASTERSLAVEMODE_DISABLE;
  if (HAL_TIMEx_MasterConfigSynchronization(&htim3, &master) != HAL_OK)
  {
    acq_status = 9U;
  }
}

static void MX_DAC_Init(void)
{
  DAC_ChannelConfTypeDef cfg = {0};

  hdac1.Instance = DAC1;
  if (HAL_DAC_Init(&hdac1) != HAL_OK) { acq_status = 10U; }

  cfg.DAC_SampleAndHold           = DAC_SAMPLEANDHOLD_DISABLE;
  cfg.DAC_Trigger                 = DAC_TRIGGER_NONE;
  cfg.DAC_OutputBuffer            = DAC_OUTPUTBUFFER_ENABLE;
  cfg.DAC_ConnectOnChipPeripheral = DAC_CHIPCONNECT_EXTERNAL;
  cfg.DAC_UserTrimming            = DAC_TRIMMING_FACTORY;
  if (HAL_DAC_ConfigChannel(&hdac1, &cfg, DAC_CHANNEL_1) != HAL_OK)
  {
    acq_status = 11U;
  }
  if (HAL_DAC_Start(&hdac1, DAC_CHANNEL_1) != HAL_OK) { acq_status = 12U; }
}

static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef gpio = {0};

  LED1_GPIO_CLK_ENABLE();
  gpio.Mode  = GPIO_MODE_OUTPUT_PP;
  gpio.Pull  = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  gpio.Pin   = LED1_PIN;
  HAL_GPIO_Init(LED1_GPIO_PORT, &gpio);
  HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN, GPIO_PIN_RESET);

  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();

  gpio.Mode = GPIO_MODE_ANALOG;
  gpio.Pull = GPIO_NOPULL;

  gpio.Pin = A0_PIN;
  HAL_GPIO_Init(A0_GPIO_PORT, &gpio);
  gpio.Pin = A1_PIN;
  HAL_GPIO_Init(A1_GPIO_PORT, &gpio);
  gpio.Pin = A2_PIN;
  HAL_GPIO_Init(A2_GPIO_PORT, &gpio);
  gpio.Pin = A3_PIN;
  HAL_GPIO_Init(A3_GPIO_PORT, &gpio);
  gpio.Pin = LOOPBACK_PIN;
  HAL_GPIO_Init(LOOPBACK_GPIO_PORT, &gpio);
}

/**
  * @brief  400 MHz CPU clock (PLL1 from HSE 8 MHz) plus a 36 MHz ADC kernel
  *         clock on PLL2P. 36 MHz is the 16-bit BOOST-mode maximum
  *         (DS12117 6.3.20) and keeps PLL1 independent.
  */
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

  pclk.PeriphClockSelection = RCC_PERIPHCLK_ADC;
  pclk.AdcClockSelection    = RCC_ADCCLKSOURCE_PLL2;
  pclk.PLL2.PLL2M           = 4;
  pclk.PLL2.PLL2N           = 180;
  pclk.PLL2.PLL2P           = 10;          /* 36 MHz */
  pclk.PLL2.PLL2Q           = 4;
  pclk.PLL2.PLL2R           = 2;
  pclk.PLL2.PLL2RGE         = RCC_PLL2VCIRANGE_1;
  pclk.PLL2.PLL2VCOSEL      = RCC_PLL2VCOWIDE;
  if (HAL_RCCEx_PeriphCLKConfig(&pclk) != HAL_OK) { Error_Handler(); }

  __HAL_RCC_CSI_ENABLE();
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  HAL_EnableCompensationCell();
}

void Error_Handler(void)
{
  __disable_irq();
  for (;;) {}
}
