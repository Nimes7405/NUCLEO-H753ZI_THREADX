/**
  ******************************************************************************
  * @file    Core/Inc/main.h
  * @brief   NUCLEO-H753ZI button-controlled LED pin definitions.
  ******************************************************************************
  */

#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32h7xx_hal.h"

/* On-board user LEDs (UM2407 Rev 6, section 7.6.1), all active HIGH:
 *   LD1 green  : PB0  (SB39 ON, SB47 OFF - default)
 *   LD2 yellow : PE1
 *   LD3 red    : PB14
 */
#define LED1_PIN            GPIO_PIN_0
#define LED1_GPIO_PORT      GPIOB
#define LED1_GPIO_CLK_ENABLE()  __HAL_RCC_GPIOB_CLK_ENABLE()

#define LED3_PIN            GPIO_PIN_14
#define LED3_GPIO_PORT      GPIOB
#define LED3_GPIO_CLK_ENABLE()  __HAL_RCC_GPIOB_CLK_ENABLE()

/* USER button B1, measured active-high (pull-down + rising edge).
 * MB1364 routes B1 to one of two pins depending on the solder bridges:
 *   SB51 ON / SB58 OFF -> PC13 (default, tamper support)
 *   SB51 OFF / SB58 ON -> PA0  (wake-up support)
 *   SB51 OFF + SB58 OFF -> B1 not connected at all
 * Both pins are configured, so the firmware works on either board build. */
#define BUTTON1_PIN          GPIO_PIN_13
#define BUTTON1_GPIO_PORT    GPIOC
#define BUTTON1_GPIO_CLK_ENABLE()  __HAL_RCC_GPIOC_CLK_ENABLE()
#define BUTTON1_IRQn         EXTI15_10_IRQn

#define BUTTON2_PIN          GPIO_PIN_0
#define BUTTON2_GPIO_PORT    GPIOA
#define BUTTON2_GPIO_CLK_ENABLE()  __HAL_RCC_GPIOA_CLK_ENABLE()
#define BUTTON2_IRQn         EXTI0_IRQn

#define BUTTON_IRQ_PRIORITY 5
#define BUTTON_DEBOUNCE_MS  50

void Error_Handler(void);

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
