/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_it.c
  * @brief   Interrupt handlers.
  *
  *   Note what is NOT here: SysTick_Handler. ThreadX supplies it from
  *   tx_initialize_low_level.S so the tick drives _tx_timer_interrupt().
  ******************************************************************************
  */

#include "main.h"
#include "stm32h7xx_it.h"
#include "tx_api.h"

extern TIM_HandleTypeDef htim_tick;

void NMI_Handler(void)
{
  for (;;) {}
}

void HardFault_Handler(void)
{
  /* Spin with interrupts off so OpenOCD can read PC/PSP and locate the fault. */
  __disable_irq();
  for (;;) {}
}

void MemManage_Handler(void)
{
  __disable_irq();
  for (;;) {}
}

void BusFault_Handler(void)
{
  __disable_irq();
  for (;;) {}
}

void UsageFault_Handler(void)
{
  __disable_irq();
  for (;;) {}
}

void DebugMon_Handler(void)
{
}

/**
  * @brief TIM2 update: HAL tick, independent of the ThreadX scheduler.
  */
void TIM2_IRQHandler(void)
{
  HAL_TIM_IRQHandler(&htim_tick);
}
