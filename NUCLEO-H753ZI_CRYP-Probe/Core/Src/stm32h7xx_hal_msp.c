/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_hal_msp.c
  * @brief   HAL MSP for the CRYP/HASH/RNG probe.
  *
  *   This file must stay in the Makefile SRCS list: without it the linker
  *   picks HAL's weak empty MSP stubs, no peripheral clock is enabled and the
  *   probe silently reads zeros.
  ******************************************************************************
  */

#include "main.h"

void HAL_MspInit(void)
{
  __HAL_RCC_SYSCFG_CLK_ENABLE();
}

void HAL_CRYP_MspInit(CRYP_HandleTypeDef *hcryp)
{
  if (hcryp->Instance != CRYP)
  {
    return;
  }

  /* CRYP is on D2 AHB2; it has no kernel-clock mux, the AES core runs from
     HCLK (200 MHz here). */
  __HAL_RCC_CRYP_CLK_ENABLE();
  __HAL_RCC_CRYP_FORCE_RESET();
  __HAL_RCC_CRYP_RELEASE_RESET();
}

void HAL_CRYP_MspDeInit(CRYP_HandleTypeDef *hcryp)
{
  if (hcryp->Instance == CRYP)
  {
    __HAL_RCC_CRYP_CLK_DISABLE();
  }
}

void HAL_HASH_MspInit(HASH_HandleTypeDef *hhash)
{
  (void)hhash;
  __HAL_RCC_HASH_CLK_ENABLE();
}

void HAL_HASH_MspDeInit(HASH_HandleTypeDef *hhash)
{
  (void)hhash;
  __HAL_RCC_HASH_CLK_DISABLE();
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
