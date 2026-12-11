/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_hal_msp.c
  * @brief   HAL MSP for the ADC integrity probe.
  *
  *   This file must stay in the Makefile SRCS list: without it the linker
  *   picks HAL's weak empty MSP stubs, no peripheral clock is enabled and the
  *   probe silently reads zeros.
  ******************************************************************************
  */

#include "main.h"

void HAL_MspInit(void)
{
  /* The H7 has no PWR clock gate; SYSCFG is needed by EXTI and the
     compensation cell setup. */
  __HAL_RCC_SYSCFG_CLK_ENABLE();
}

void HAL_ADC_MspInit(ADC_HandleTypeDef *hadc)
{
  if (hadc->Instance == ADC1)
  {
    __HAL_RCC_ADC12_CLK_ENABLE();
  }
  else if (hadc->Instance == ADC3)
  {
    __HAL_RCC_ADC3_CLK_ENABLE();
  }
  else
  {
    /* nothing to do */
  }
}

void HAL_ADC_MspDeInit(ADC_HandleTypeDef *hadc)
{
  if (hadc->Instance == ADC1)
  {
    __HAL_RCC_ADC12_CLK_DISABLE();
  }
  else if (hadc->Instance == ADC3)
  {
    __HAL_RCC_ADC3_CLK_DISABLE();
  }
  else
  {
    /* nothing to do */
  }
}

void HAL_DAC_MspInit(DAC_HandleTypeDef *hdac)
{
  GPIO_InitTypeDef gpio = {0};

  if (hdac->Instance != DAC1)
  {
    return;
  }

  __HAL_RCC_DAC12_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();

  gpio.Pin  = LOOPBACK_PIN;         /* PA4 = DAC1_OUT1 */
  gpio.Mode = GPIO_MODE_ANALOG;
  gpio.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(LOOPBACK_GPIO_PORT, &gpio);
}

void HAL_DAC_MspDeInit(DAC_HandleTypeDef *hdac)
{
  if (hdac->Instance == DAC1)
  {
    __HAL_RCC_DAC12_CLK_DISABLE();
  }
}

void HAL_TIM_Base_MspInit(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM3)
  {
    __HAL_RCC_TIM3_CLK_ENABLE();
  }
}
