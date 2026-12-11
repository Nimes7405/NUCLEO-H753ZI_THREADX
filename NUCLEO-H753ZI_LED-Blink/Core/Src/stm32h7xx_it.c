/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_it.c
  * @brief   Cortex-M7 exception handlers.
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
  * @brief EXTI line 10..15 interrupt (USER button B1 = PC13).
  */
void EXTI15_10_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(BUTTON1_PIN);   /* PC13 */
}

void EXTI0_IRQHandler(void)
{
  HAL_GPIO_EXTI_IRQHandler(BUTTON2_PIN);   /* PA0  */
}
