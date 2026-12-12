/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_hal_msp.c
  * @brief   HAL MSP: clocks and pin muxing for every peripheral in use.
  *
  *   Must stay in the Makefile SRCS list - without it the linker picks HAL's
  *   weak empty MSP stubs, no clock is enabled and everything stays dead.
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
  else if (htim->Instance == TIM3)
  {
    __HAL_RCC_TIM3_CLK_ENABLE();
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

  /* PD8 = USART3_TX, PD9 = USART3_RX to ST-LINK-V3E (UM2407 Table 10). */
  gpio.Pin       = CONSOLE_TX_PIN | CONSOLE_RX_PIN;
  gpio.Mode      = GPIO_MODE_AF_PP;
  gpio.Pull      = GPIO_PULLUP;
  gpio.Speed     = GPIO_SPEED_FREQ_LOW;
  gpio.Alternate = CONSOLE_AF;
  HAL_GPIO_Init(CONSOLE_GPIO_PORT, &gpio);
}

void HAL_ADC_MspInit(ADC_HandleTypeDef *hadc)
{
  GPIO_InitTypeDef gpio = {0};

  __HAL_RCC_ADC12_CLK_ENABLE();
  /* ADC3 carries the internal channels (VREFINT, temperature, VBAT/4); they are
     wired inside the package, so this only needs the clock. */
  __HAL_RCC_ADC3_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();

  gpio.Mode = GPIO_MODE_ANALOG;
  gpio.Pull = GPIO_NOPULL;

  if (hadc->Instance == ADC1)
  {
    /* A0=PA3/INP15, A1=PC0/INP10, A2=PC3/INP13, A3=PB1/INP5 (UM2407 Table 20). */
    gpio.Pin = GPIO_PIN_3;
    HAL_GPIO_Init(GPIOA, &gpio);
    gpio.Pin = GPIO_PIN_0 | GPIO_PIN_3;
    HAL_GPIO_Init(GPIOC, &gpio);
    gpio.Pin = GPIO_PIN_1;
    HAL_GPIO_Init(GPIOB, &gpio);
  }
  else if (hadc->Instance == ADC2)
  {
    /* ADC2 only ever samples PA4 for the DAC loopback check. */
    gpio.Pin = GPIO_PIN_4;
    HAL_GPIO_Init(GPIOA, &gpio);
  }
  else
  {
    /* ADC3 reads internal channels only: nothing to route. */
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

  gpio.Pin  = GPIO_PIN_4;          /* PA4 = DAC1_OUT1 */
  gpio.Mode = GPIO_MODE_ANALOG;
  gpio.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &gpio);
}

void HAL_SPI_MspInit(SPI_HandleTypeDef *hspi)
{
  GPIO_InitTypeDef gpio = {0};

  if (hspi->Instance != SPI1)
  {
    return;
  }

  __HAL_RCC_SPI1_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOD_CLK_ENABLE();

  /* SCK = PA5 (D13), MISO = PA6 (D12), MOSI = PB5 (D11): Arduino SPI header
     on UM2407 Table 19/20. MISO keeps a pull-up so an absent card reads 0xFF
     instead of noise. */
  gpio.Mode      = GPIO_MODE_AF_PP;
  gpio.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
  gpio.Alternate = GPIO_AF5_SPI1;

  gpio.Pull = GPIO_NOPULL;
  gpio.Pin  = GPIO_PIN_5;
  HAL_GPIO_Init(GPIOA, &gpio);

  gpio.Pull = GPIO_PULLUP;
  gpio.Pin  = GPIO_PIN_6;
  HAL_GPIO_Init(GPIOA, &gpio);

  gpio.Pull = GPIO_NOPULL;
  gpio.Pin  = GPIO_PIN_5;
  HAL_GPIO_Init(GPIOB, &gpio);

  /* CS on D10 is driven by software and must idle high. */
  gpio.Mode  = GPIO_MODE_OUTPUT_PP;
  gpio.Pull  = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_HIGH;
  gpio.Pin   = GPIO_PIN_14;
  HAL_GPIO_Init(GPIOD, &gpio);
  HAL_GPIO_WritePin(GPIOD, GPIO_PIN_14, GPIO_PIN_SET);
}
