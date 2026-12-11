/**
  ******************************************************************************
  * @file    Core/Src/main.c
  * @brief   USER button interrupt toggles LD1 on NUCLEO-H753ZI at 400 MHz.
  *
  *   Clock tree (same parameters as ST's official PWR_VOS0_480MHZ example,
  *   400 MHz variant):
  *     HSE 8 MHz (ST-LINK MCO, bypass) -> PLL1 (M=4, N=400, P=2)
  *     SYSCLK = 400 MHz, AXI/AHB = 200 MHz (AHB /2 - the H743/753 AXI domain
  *     is limited to 200 MHz), APB1/2/3/4 = 100 MHz, VOS1, Flash 2 WS.
  *
  *   LD1 (PB0) is toggled from the USER button interrupt (PC13 / EXTI13,
  *   rising edge, active-high with an internal pull-down -
  *   with a 50 ms software debounce). The CPU stays in __WFI() between
  *   events - SysTick still wakes it once per ms to keep HAL_GetTick alive.
  ******************************************************************************
  */

#include "main.h"

static void SystemClock_Config(void);
static void MX_GPIO_Init(void);

/* Timestamp of the last accepted press, used by the debounce in the ISR. */
static volatile uint32_t last_press_tick = 0;

/* Readable over OpenOCD (`mrw <addr>`) - handy to verify the button path. */
volatile uint32_t button_press_count = 0;

/* 0 = 400 MHz reached; 1..6 = fallback reason (see SystemClock_Config) */
volatile uint32_t clock_status = 0;

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();

  for (;;)
  {
    __WFI();
  }
}

static void SystemClock_Config(void)
{
  RCC_OscInitTypeDef osc = {0};
  RCC_ClkInitTypeDef clk = {0};
  uint32_t t0;

  /* --- RM0433 6.4.1 "System supply startup", step 5 ----------------------
     The supply configuration must be programmed and ACTVOSRDY must read 1
     BEFORE VOS is touched: while ACTVOSRDY is 0 the device is in Run* mode,
     where "write accesses to the RAMs are not permitted and VOS shall not be
     changed". Skipping this made VOSRDY never assert and the board hang.
     Every wait below is bounded so a failure degrades to 64 MHz HSI instead
     of hanging the board. */
  if (HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY) != HAL_OK)
  {
    clock_status = 1;
    return;
  }

  t0 = HAL_GetTick();
  while (!__HAL_PWR_GET_FLAG(PWR_FLAG_ACTVOSRDY))
  {
    if ((HAL_GetTick() - t0) > 100U) { clock_status = 2; return; }
  }

  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
  t0 = HAL_GetTick();
  while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY))
  {
    if ((HAL_GetTick() - t0) > 100U) { clock_status = 3; return; }
  }

  osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  osc.HSEState       = RCC_HSE_BYPASS;      /* 8 MHz from ST-LINK MCO */
  osc.HSIState       = RCC_HSI_OFF;
  osc.CSIState       = RCC_CSI_OFF;
  osc.PLL.PLLState   = RCC_PLL_ON;
  osc.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
  osc.PLL.PLLM       = 4;                   /* 8 MHz / 4 = 2 MHz VCO input */
  osc.PLL.PLLN       = 400;                 /* 2 MHz * 400 = 800 MHz VCO   */
  osc.PLL.PLLP       = 2;                   /* 800 MHz / 2 = 400 MHz SYSCLK*/
  osc.PLL.PLLQ       = 4;                   /* 200 MHz                     */
  osc.PLL.PLLR       = 2;                   /* 400 MHz                     */
  osc.PLL.PLLFRACN   = 0;
  osc.PLL.PLLRGE     = RCC_PLL1VCIRANGE_1;  /* 2-4 MHz VCO input range     */
  osc.PLL.PLLVCOSEL  = RCC_PLL1VCOWIDE;     /* wide VCO 192-836 MHz        */
  if (HAL_RCC_OscConfig(&osc) != HAL_OK)
  {
    clock_status = 4;
    return;
  }

  clk.ClockType      = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                       RCC_CLOCKTYPE_D1PCLK1 | RCC_CLOCKTYPE_PCLK1 |
                       RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_D3PCLK1;
  clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
  clk.SYSCLKDivider  = RCC_SYSCLK_DIV1;
  clk.AHBCLKDivider  = RCC_HCLK_DIV2;       /* 400 -> 200 MHz (AXI max)    */
  clk.APB3CLKDivider = RCC_APB3_DIV2;
  clk.APB1CLKDivider = RCC_APB1_DIV2;
  clk.APB2CLKDivider = RCC_APB2_DIV2;
  clk.APB4CLKDivider = RCC_APB4_DIV2;
  if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK)
  {
    clock_status = 5;
    return;
  }

  /* I/O compensation cell is recommended above ~100 MHz for GPIO/SPI/FMC.
     It needs the CSI clock and the SYSCFG clock. */
  __HAL_RCC_CSI_ENABLE();
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  HAL_EnableCompensationCell();

  clock_status = (SystemCoreClock == 400000000UL) ? 0U : 6U;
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

  HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN, GPIO_PIN_RESET);  /* start OFF */

  /* The board was measured active-high: B1 connects the input to VDD when
     pressed. Use a pull-down and detect the press on its rising edge. */
  gpio.Mode  = GPIO_MODE_IT_RISING;
  gpio.Pull  = GPIO_PULLDOWN;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;

  BUTTON1_GPIO_CLK_ENABLE();
  gpio.Pin = BUTTON1_PIN;
  HAL_GPIO_Init(BUTTON1_GPIO_PORT, &gpio);
  HAL_NVIC_SetPriority(BUTTON1_IRQn, BUTTON_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(BUTTON1_IRQn);

  BUTTON2_GPIO_CLK_ENABLE();
  gpio.Pin = BUTTON2_PIN;
  HAL_GPIO_Init(BUTTON2_GPIO_PORT, &gpio);
  HAL_NVIC_SetPriority(BUTTON2_IRQn, BUTTON_IRQ_PRIORITY, 0);
  HAL_NVIC_EnableIRQ(BUTTON2_IRQn);
}

/**
  * @brief  Weak HAL callback, overridden here. Runs in interrupt context.
  */
void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)
{
  if ((GPIO_Pin != BUTTON1_PIN) && (GPIO_Pin != BUTTON2_PIN))
  {
    return;
  }

  /* Bouncing on a mechanical switch produces several rising edges within a
     few ms - only the first one of each burst is accepted. */
  uint32_t now = HAL_GetTick();
  if ((now - last_press_tick) < BUTTON_DEBOUNCE_MS)
  {
    return;
  }
  last_press_tick = now;
  button_press_count++;

  HAL_GPIO_TogglePin(LED1_GPIO_PORT, LED1_PIN);
}

void Error_Handler(void)
{
  __disable_irq();
  for (;;) {}
}
