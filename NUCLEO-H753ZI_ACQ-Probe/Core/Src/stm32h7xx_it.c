/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_it.c
  * @brief   Cortex-M7 exception handlers for the ADC probe.
  ******************************************************************************
  */

#include "main.h"
#include "stm32h7xx_it.h"

void NMI_Handler(void)
{
  for (;;) {}
}

void HardFault_Handler(void)
{
  for (;;) {}
}

void MemManage_Handler(void)
{
  for (;;) {}
}

void BusFault_Handler(void)
{
  for (;;) {}
}

void UsageFault_Handler(void)
{
  for (;;) {}
}

void SVC_Handler(void)
{
}

void DebugMon_Handler(void)
{
}

void PendSV_Handler(void)
{
}

void SysTick_Handler(void)
{
  HAL_IncTick();
}

/**
  * @brief DMA1 stream 1: ADC1 half/full transfer events.
  */
void DMA1_Stream1_IRQHandler(void)
{
  HAL_DMA_IRQHandler(&hdma_adc1);
}

/**
  * @brief TIM3 update: the ADC start-of-conversion trigger.
  */
void TIM3_IRQHandler(void)
{
  HAL_TIM_IRQHandler(&htim3);
}
