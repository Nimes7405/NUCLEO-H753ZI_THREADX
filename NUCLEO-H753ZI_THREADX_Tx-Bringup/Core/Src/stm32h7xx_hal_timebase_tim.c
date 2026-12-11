/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_hal_timebase_tim.c
  * @brief   HAL time base on TIM2, leaving SysTick to ThreadX.
  *
  *   ThreadX owns SysTick (it is its system timer). If the HAL also counted
  *   SysTick interrupts, HAL_IncTick() would be called from the ThreadX timer
  *   ISR and every HAL_Delay()/HAL_GetTick() would depend on the scheduler
  *   being alive. TIM2 keeps the two time bases independent.
  ******************************************************************************
  */

#include "main.h"

TIM_HandleTypeDef htim_tick;

HAL_StatusTypeDef HAL_InitTick(uint32_t tick_priority)
{
  RCC_ClkInitTypeDef clock_config = {0};
  uint32_t flash_latency = 0U;
  uint32_t apb1_prescaler;
  uint32_t timer_clock;
  uint32_t prescaler;
  HAL_StatusTypeDef status;

  __HAL_RCC_TIM2_CLK_ENABLE();
  HAL_RCC_GetClockConfig(&clock_config, &flash_latency);

  /* On the H7 the timer kernel clock is 2 x PCLK1 whenever APB1 is divided. */
  apb1_prescaler = clock_config.APB1CLKDivider;
  timer_clock = HAL_RCC_GetPCLK1Freq();
  if (apb1_prescaler != RCC_HCLK_DIV1)
  {
    timer_clock *= 2U;
  }

  prescaler = (timer_clock / 100000U) - 1U;

  htim_tick.Instance               = TIM2;
  htim_tick.Init.Prescaler         = prescaler;
  htim_tick.Init.CounterMode       = TIM_COUNTERMODE_UP;
  htim_tick.Init.Period            = 99U;          /* 100 kHz / 100 = 1 kHz */
  htim_tick.Init.ClockDivision     = TIM_CLOCKDIVISION_DIV1;
  htim_tick.Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;

  status = HAL_TIM_Base_Init(&htim_tick);
  if (status != HAL_OK) { return status; }

  status = HAL_TIM_Base_Start_IT(&htim_tick);
  if (status != HAL_OK) { return status; }

  HAL_NVIC_SetPriority(TIM2_IRQn, tick_priority, 0U);
  HAL_NVIC_EnableIRQ(TIM2_IRQn);
  uwTickPrio = tick_priority;
  return HAL_OK;
}

void HAL_SuspendTick(void)
{
  __HAL_TIM_DISABLE_IT(&htim_tick, TIM_IT_UPDATE);
}

void HAL_ResumeTick(void)
{
  __HAL_TIM_ENABLE_IT(&htim_tick, TIM_IT_UPDATE);
}
