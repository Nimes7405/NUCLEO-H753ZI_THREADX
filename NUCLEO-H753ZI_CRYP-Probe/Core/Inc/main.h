/**
  ******************************************************************************
  * @file    Core/Inc/main.h
  * @brief   NUCLEO-H753ZI CRYP/HASH/RNG probe - pin definitions.
  ******************************************************************************
  */

#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32h7xx_hal.h"

/* On-board user LEDs (UM2407 Rev 6 section 7.6.1): LD1 green on PB0,
   LD3 red on PB14, both active high. */
#define LED1_PIN            GPIO_PIN_0
#define LED1_GPIO_PORT      GPIOB
#define LED3_PIN            GPIO_PIN_14
#define LED3_GPIO_PORT      GPIOB
#define LED_GPIO_CLK_ENABLE()   __HAL_RCC_GPIOB_CLK_ENABLE()

/* USART3 on PD8/PD9 goes to the ST-LINK-V3E virtual COM port (UM2407
   Table 10); same console as the ThreadX projects. */
#define CONSOLE_UART        USART3
#define CONSOLE_BAUD        115200U
#define CONSOLE_TX_PIN      GPIO_PIN_8
#define CONSOLE_RX_PIN      GPIO_PIN_9
#define CONSOLE_GPIO_PORT   GPIOD
#define CONSOLE_AF          GPIO_AF7_USART3

void Error_Handler(void);

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
