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

/* Console (USART3, ST-LINK VCP). Defined in main.c, mutex-protected so the
   ThreadX threads can share one UART. */
void con_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Polled UART write with no locking: usable before the kernel starts and from
   fault handlers. */
void con_raw(const char *s);
void con_raw_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
