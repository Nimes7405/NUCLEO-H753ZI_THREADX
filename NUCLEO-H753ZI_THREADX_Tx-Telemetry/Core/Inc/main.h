/**
  ******************************************************************************
  * @file    Core/Inc/main.h
  * @brief   NUCLEO-H753ZI ThreadX bring-up - board definitions.
  ******************************************************************************
  */

#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32h7xx_hal.h"
#include "tx_api.h"
#include "app_console.h"

/* LD1 green, PB0, active high (UM2407 Rev 6 section 7.6.1). */
#define LED1_PIN            GPIO_PIN_0
#define LED1_GPIO_PORT      GPIOB
#define LED1_GPIO_CLK_ENABLE()  __HAL_RCC_GPIOB_CLK_ENABLE()

/* USART3 on PD8/PD9 = ST-LINK virtual COM port (UM2407 Table 10). */
#define CONSOLE_UART        USART3
#define CONSOLE_BAUD        115200U
#define CONSOLE_TX_PIN      GPIO_PIN_8
#define CONSOLE_RX_PIN      GPIO_PIN_9
#define CONSOLE_GPIO_PORT   GPIOD
#define CONSOLE_AF          GPIO_AF7_USART3

void Error_Handler(void);

/* 1 while the monitor thread prints its 1 s status line (`net log`). */
extern volatile uint32_t monitor_log_on;

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
