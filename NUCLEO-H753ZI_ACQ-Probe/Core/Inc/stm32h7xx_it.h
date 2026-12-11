/**
  ******************************************************************************
  * @file    Core/Inc/stm32h7xx_it.h
  * @brief   Interrupt handler declarations.
  ******************************************************************************
  */

#ifndef __STM32H7xx_IT_H
#define __STM32H7xx_IT_H

#ifdef __cplusplus
extern "C" {
#endif

#include "stm32h7xx_hal.h"

/* ADC acquisition handles, defined in main.c. */
extern DMA_HandleTypeDef hdma_adc1;
extern TIM_HandleTypeDef htim3;

void NMI_Handler(void);
void HardFault_Handler(void);
void MemManage_Handler(void);
void BusFault_Handler(void);
void UsageFault_Handler(void);
void SVC_Handler(void);
void DebugMon_Handler(void);
void PendSV_Handler(void);
void SysTick_Handler(void);
void DMA1_Stream1_IRQHandler(void);
void TIM3_IRQHandler(void);

#ifdef __cplusplus
}
#endif

#endif /* __STM32H7xx_IT_H */
