/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_hal_msp.c
  * @brief   HAL MSP for the ThreadX bring-up.
  ******************************************************************************
  */

#include "main.h"

void HAL_MspInit(void)
{
  __HAL_RCC_SYSCFG_CLK_ENABLE();
}

void HAL_TIM_Base_MspInit(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM2)
  {
    __HAL_RCC_TIM2_CLK_ENABLE();
  }
}

void HAL_UART_MspInit(UART_HandleTypeDef *huart)
{
  GPIO_InitTypeDef gpio = {0};

  if (huart->Instance != CONSOLE_UART)
  {
    return;
  }

  __HAL_RCC_USART3_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();

  /* PD8 = USART3_TX, PD9 = USART3_RX, both to ST-LINK-V3E (UM2407 Table 10). */
  gpio.Pin       = CONSOLE_TX_PIN | CONSOLE_RX_PIN;
  gpio.Mode      = GPIO_MODE_AF_PP;
  gpio.Pull      = GPIO_PULLUP;
  gpio.Speed     = GPIO_SPEED_FREQ_LOW;
  gpio.Alternate = CONSOLE_AF;
  HAL_GPIO_Init(CONSOLE_GPIO_PORT, &gpio);
}

void HAL_UART_MspDeInit(UART_HandleTypeDef *huart)
{
  if (huart->Instance == CONSOLE_UART)
  {
    __HAL_RCC_USART3_CLK_DISABLE();
    HAL_GPIO_DeInit(CONSOLE_GPIO_PORT, CONSOLE_TX_PIN | CONSOLE_RX_PIN);
  }
}

void HAL_RNG_MspInit(RNG_HandleTypeDef *hrng)
{
  if (hrng->Instance != RNG)
  {
    return;
  }

  __HAL_RCC_RNG_CLK_ENABLE();
  __HAL_RCC_RNG_FORCE_RESET();
  __HAL_RCC_RNG_RELEASE_RESET();
}

void HAL_RNG_MspDeInit(RNG_HandleTypeDef *hrng)
{
  if (hrng->Instance == RNG)
  {
    __HAL_RCC_RNG_CLK_DISABLE();
  }
}
