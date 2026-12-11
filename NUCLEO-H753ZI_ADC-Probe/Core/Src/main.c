/**
  ******************************************************************************
  * @file    Core/Src/main.c
  * @brief   STM32H753ZI ADC integrity probe.
  *
  *   The NUCLEO-H563ZI data-logger project died on a hardware fault: every
  *   external ADC channel read a fixed ~1.2 V no matter what the pin was
  *   driven with, while the internal channels (VREFINT, temperature) were
  *   correct. Before moving that project to the H753ZI the same question has
  *   to be answered here, preferably without asking anyone to wire anything.
  *
  *   The self-test uses a pad that is both a DAC output and an ADC input:
  *   DAC1_OUT1 drives PA4 while ADC1_INP18 samples the same PA4 pad. A
  *   converter that cannot follow its own DAC is broken no matter what is
  *   wired to the Arduino header.
  *
  *   Everything observable lives in `probe_*` variables so OpenOCD can read
  *   them over SWD with `mrw`, no UART needed.
  ******************************************************************************
  */

#include "main.h"

static ADC_HandleTypeDef hadc1;
static ADC_HandleTypeDef hadc3;
static DAC_HandleTypeDef hdac1;

static void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static void MX_DAC_Init(void);
static void MX_ADC1_Init(void);
static void MX_ADC3_Init(void);
static uint16_t adc_sample(ADC_HandleTypeDef *hadc, uint32_t channel);

/* ---- OpenOCD-observable results ------------------------------------------ */

volatile uint32_t probe_passes   = 0;  /* completed scan passes            */
volatile uint32_t probe_errors   = 0;  /* failed HAL call count            */
volatile uint32_t probe_loopback_span = 0; /* max-min over the DAC sweep  */

volatile uint16_t probe_a0       = 0;  /* PA3   ADC1_INP15 */
volatile uint16_t probe_a1       = 0;  /* PC0   ADC1_INP10 */
volatile uint16_t probe_a2       = 0;  /* PC3   ADC1_INP13 */
volatile uint16_t probe_a3       = 0;  /* PB1   ADC1_INP5  */
volatile uint16_t probe_pa4      = 0;  /* PA4   ADC1_INP18 (DAC1_OUT1) */
volatile uint16_t probe_vrefint  = 0;  /* ADC3 internal, nominal 1210 mV */
volatile uint16_t probe_ts       = 0;  /* ADC3 internal temperature      */

/* ADC reading for each DAC code in the sweep, filled once at start-up. */
static const uint16_t probe_dac_codes[8] = {0, 585, 1170, 1755,
                                            2340, 2925, 3510, 4095};
volatile uint16_t probe_sweep[8] = {0};

/* VREFINT is 1210 mV typical; scaling by it turns raw codes into millivolts
 * without assuming the 3.3 V rail is exactly 3.3 V. */
volatile uint32_t probe_vdda_mv = 0;

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();
  MX_DAC_Init();
  MX_ADC1_Init();
  MX_ADC3_Init();

  HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN, GPIO_PIN_RESET);

  /* ---- DAC -> ADC loopback sweep, once ---- */
  for (uint32_t i = 0; i < 8U; i++)
  {
    (void)HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R,
                           probe_dac_codes[i]);
    HAL_Delay(2U);
    uint32_t acc = 0;
    for (uint32_t n = 0; n < 16U; n++)
    {
      acc += adc_sample(&hadc1, ADC_CHANNEL_18);
    }
    probe_sweep[i] = (uint16_t)(acc / 16U);
  }

  uint16_t lo = probe_sweep[0];
  uint16_t hi = probe_sweep[0];
  for (uint32_t i = 1; i < 8U; i++)
  {
    if (probe_sweep[i] < lo) { lo = probe_sweep[i]; }
    if (probe_sweep[i] > hi) { hi = probe_sweep[i]; }
  }
  probe_loopback_span = (uint32_t)(hi - lo);

  /* Park the DAC mid-scale so a scope on PA4 shows a known 1.65 V. */
  (void)HAL_DAC_SetValue(&hdac1, DAC_CHANNEL_1, DAC_ALIGN_12B_R, 2048U);

  /* ---- continuous scan of the header inputs ---- */
  for (;;)
  {
    probe_a0 = adc_sample(&hadc1, ADC_CHANNEL_15);
    probe_a1 = adc_sample(&hadc1, ADC_CHANNEL_10);
    probe_a2 = adc_sample(&hadc1, ADC_CHANNEL_13);
    probe_a3 = adc_sample(&hadc1, ADC_CHANNEL_5);
    probe_pa4 = adc_sample(&hadc1, ADC_CHANNEL_18);
    probe_vrefint = adc_sample(&hadc3, ADC_CHANNEL_VREFINT);
    probe_ts = adc_sample(&hadc3, ADC_CHANNEL_TEMPSENSOR);

    if (probe_vrefint != 0U)
    {
      /* VREFINT is 1210 mV regardless of VDDA, so the code it produces is
         proportional to 1/VDDA: VDDA = 65535 * 1210 mV / code. */
      probe_vdda_mv = (uint32_t)((65535ULL * 1210ULL) / probe_vrefint);
    }
    probe_passes++;

    /* LD1 heartbeat: proves the loop is running while sampling. */
    HAL_GPIO_TogglePin(LED1_GPIO_PORT, LED1_PIN);
    HAL_Delay(20U);
  }
}

/**
  * @brief  One polled conversion on an already-initialised ADC instance.
  *         Reconfigures rank 1 on every call, which is the simplest way to
  *         walk channels without involving DMA - if this path fails the ADC
  *         is at fault, not the transfer engine.
  */
static uint16_t adc_sample(ADC_HandleTypeDef *hadc, uint32_t channel)
{
  ADC_ChannelConfTypeDef cfg = {0};
  uint16_t value = 0;

  cfg.Channel      = channel;
  cfg.Rank         = ADC_REGULAR_RANK_1;
  cfg.SamplingTime = ADC_SAMPLETIME_810CYCLES_5;
  cfg.SingleDiff   = ADC_SINGLE_ENDED;
  cfg.OffsetNumber = ADC_OFFSET_NONE;

  if (HAL_ADC_ConfigChannel(hadc, &cfg) != HAL_OK) { probe_errors++; return 0U; }
  if (HAL_ADC_Start(hadc) != HAL_OK)               { probe_errors++; return 0U; }
  if (HAL_ADC_PollForConversion(hadc, 10U) != HAL_OK)
  {
    probe_errors++;
    (void)HAL_ADC_Stop(hadc);
    return 0U;
  }
  value = (uint16_t)HAL_ADC_GetValue(hadc);
  (void)HAL_ADC_Stop(hadc);
  return value;
}

/**
  * @brief  400 MHz CPU clock (PLL1 from HSE 8 MHz) plus a 36 MHz ADC kernel
  *         clock on PLL2P. 36 MHz is the datasheet maximum for the 16-bit ADC
  *         in BOOST mode (DS12117 6.3.20), and PLL2 leaves PLL1 untouched.
  *         PLL2: 8 MHz / 4 = 2 MHz input, x180 = 360 MHz VCO, /10 = 36 MHz.
  */
static void SystemClock_Config(void)
{
  RCC_OscInitTypeDef osc = {0};
  RCC_ClkInitTypeDef clk = {0};
  RCC_PeriphCLKInitTypeDef pclk = {0};
  uint32_t t0;

  /* RM0433 6.4.1: supply configuration and ACTVOSRDY must be settled before
     VOS is programmed, otherwise VOSRDY never asserts. */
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

  osc.OscillatorType  = RCC_OSCILLATORTYPE_HSE;
  osc.HSEState        = RCC_HSE_BYPASS;      /* 8 MHz from ST-LINK MCO */
  osc.HSIState        = RCC_HSI_OFF;
  osc.CSIState        = RCC_CSI_OFF;
  osc.PLL.PLLState    = RCC_PLL_ON;
  osc.PLL.PLLSource   = RCC_PLLSOURCE_HSE;
  osc.PLL.PLLM        = 4;
  osc.PLL.PLLN        = 400;
  osc.PLL.PLLP        = 2;                   /* 400 MHz SYSCLK */
  osc.PLL.PLLQ        = 4;
  osc.PLL.PLLR        = 2;
  osc.PLL.PLLRGE      = RCC_PLL1VCIRANGE_1;
  osc.PLL.PLLVCOSEL   = RCC_PLL1VCOWIDE;
  if (HAL_RCC_OscConfig(&osc) != HAL_OK) { Error_Handler(); }

  clk.ClockType      = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                       RCC_CLOCKTYPE_D1PCLK1 | RCC_CLOCKTYPE_PCLK1 |
                       RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_D3PCLK1;
  clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
  clk.SYSCLKDivider  = RCC_SYSCLK_DIV1;
  clk.AHBCLKDivider  = RCC_HCLK_DIV2;        /* AXI is limited to 200 MHz */
  clk.APB3CLKDivider = RCC_APB3_DIV2;
  clk.APB1CLKDivider = RCC_APB1_DIV2;
  clk.APB2CLKDivider = RCC_APB2_DIV2;
  clk.APB4CLKDivider = RCC_APB4_DIV2;
  if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK) { Error_Handler(); }

  /* PLL2 feeds the ADC kernel clock. Select RCC_ADCCLKSOURCE_PLL2 and the
     HAL programs PLL2 from the same structure (stm32h7xx_hal_rcc_ex.c). */
  pclk.PeriphClockSelection = RCC_PERIPHCLK_ADC;
  pclk.AdcClockSelection    = RCC_ADCCLKSOURCE_PLL2;
  pclk.PLL2.PLL2M           = 4;             /* 2 MHz VCO input  */
  pclk.PLL2.PLL2N           = 180;           /* 360 MHz VCO      */
  pclk.PLL2.PLL2P           = 10;            /* 36 MHz ADC clock */
  pclk.PLL2.PLL2Q           = 4;
  pclk.PLL2.PLL2R           = 2;
  pclk.PLL2.PLL2RGE         = RCC_PLL2VCIRANGE_1;
  pclk.PLL2.PLL2VCOSEL      = RCC_PLL2VCOWIDE;
  if (HAL_RCCEx_PeriphCLKConfig(&pclk) != HAL_OK) { Error_Handler(); }

  __HAL_RCC_CSI_ENABLE();
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  HAL_EnableCompensationCell();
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

  /* Analog pins: no pull, no output driver. */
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

static void MX_DAC_Init(void)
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
}

static void MX_ADC1_Init(void)
{
  hadc1.Instance                      = ADC1;
  hadc1.Init.ClockPrescaler           = ADC_CLOCK_ASYNC_DIV1;
  hadc1.Init.Resolution               = ADC_RESOLUTION_16B;
  hadc1.Init.ScanConvMode             = ADC_SCAN_DISABLE;
  hadc1.Init.EOCSelection             = ADC_EOC_SINGLE_CONV;
  hadc1.Init.LowPowerAutoWait         = DISABLE;
  hadc1.Init.ContinuousConvMode       = DISABLE;
  hadc1.Init.NbrOfConversion          = 1U;
  hadc1.Init.DiscontinuousConvMode    = DISABLE;
  hadc1.Init.ExternalTrigConv         = ADC_SOFTWARE_START;
  hadc1.Init.ExternalTrigConvEdge     = ADC_EXTERNALTRIGCONVEDGE_NONE;
  hadc1.Init.ConversionDataManagement = ADC_CONVERSIONDATA_DR;
  hadc1.Init.Overrun                  = ADC_OVR_DATA_OVERWRITTEN;
  hadc1.Init.LeftBitShift             = ADC_LEFTBITSHIFT_NONE;
  hadc1.Init.OversamplingMode         = DISABLE;
  if (HAL_ADC_Init(&hadc1) != HAL_OK) { Error_Handler(); }

  if (HAL_ADCEx_Calibration_Start(&hadc1, ADC_CALIB_OFFSET_LINEARITY,
                                  ADC_SINGLE_ENDED) != HAL_OK)
  {
    Error_Handler();
  }
}

static void MX_ADC3_Init(void)
{
  /* VREFINT and the temperature sensor are wired to ADC3 only on this
     device (stm32h7xx_ll_adc.h LL_ADC_CHANNEL_VREFINT comment). */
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
  if (HAL_ADC_Init(&hadc3) != HAL_OK) { Error_Handler(); }

  if (HAL_ADCEx_Calibration_Start(&hadc3, ADC_CALIB_OFFSET_LINEARITY,
                                  ADC_SINGLE_ENDED) != HAL_OK)
  {
    Error_Handler();
  }
}

void Error_Handler(void)
{
  __disable_irq();
  for (;;) {}
}
