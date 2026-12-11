/**
  ******************************************************************************
  * @file    Core/Inc/main.h
  * @brief   NUCLEO-H753ZI ADC integrity probe - pin definitions.
  ******************************************************************************
  */

#ifndef __MAIN_H
#define __MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32h7xx_hal.h"

/* On-board user LED LD1: PB0, active high (UM2407 Rev 6 section 7.6.1). */
#define LED1_PIN            GPIO_PIN_0
#define LED1_GPIO_PORT      GPIOB
#define LED1_GPIO_CLK_ENABLE()  __HAL_RCC_GPIOB_CLK_ENABLE()

/* Analog inputs under test. Pin names follow the Arduino silk screen in
 * UM2407 Table 20 (ZIO connector CN9). */
#define A0_PIN              GPIO_PIN_3      /* PA3 - ADC1_INP15 */
#define A0_GPIO_PORT        GPIOA
#define A1_PIN              GPIO_PIN_0      /* PC0 - ADC1_INP10 */
#define A1_GPIO_PORT        GPIOC
#define A2_PIN              GPIO_PIN_3      /* PC3 - ADC1_INP13 */
#define A2_GPIO_PORT        GPIOC
#define A3_PIN              GPIO_PIN_1      /* PB1 - ADC1_INP5  */
#define A3_GPIO_PORT        GPIOB

/* PA4 is DAC1_OUT1 and ADC12_INP18 on the same pad (DS12117 pin table), which
 * is what makes a loopback self-test possible without any wiring. */
#define LOOPBACK_PIN        GPIO_PIN_4
#define LOOPBACK_GPIO_PORT  GPIOA

void Error_Handler(void);

#ifdef __cplusplus
}
#endif

#endif /* __MAIN_H */
