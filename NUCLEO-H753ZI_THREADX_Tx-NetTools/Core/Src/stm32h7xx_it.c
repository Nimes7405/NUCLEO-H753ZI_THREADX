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
#include "app_eth.h"
#include "stm32h7xx_it.h"
#include "tx_api.h"

extern TIM_HandleTypeDef htim_tick;

void NMI_Handler(void)
{
  for (;;) {}
}

void HardFault_Handler(void)
{
  uint32_t lr;
  uint32_t *sp;

  __disable_irq();

  __asm volatile ("mov %0, lr" : "=r"(lr));
  sp = (uint32_t *)(((lr & 0x4U) != 0U) ? __get_PSP() : __get_MSP());

  con_raw("\r\n!HARDFAULT\r\n");
  con_raw_printf(" pc=%08lx lr=%08lx xpsr=%08lx sp=%08lx\r\n",
                 (unsigned long)sp[6], (unsigned long)sp[5], (unsigned long)sp[7],
                 (unsigned long)sp);
  con_raw_printf(" r0=%08lx r1=%08lx r2=%08lx r3=%08lx r12=%08lx\r\n",
                 (unsigned long)sp[0], (unsigned long)sp[1], (unsigned long)sp[2],
                 (unsigned long)sp[3], (unsigned long)sp[4]);
  con_raw_printf(" cfsr=%08lx hfsr=%08lx mmfar=%08lx bfar=%08lx\r\n",
                 (unsigned long)SCB->CFSR, (unsigned long)SCB->HFSR,
                 (unsigned long)SCB->MMFAR, (unsigned long)SCB->BFAR);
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

/**
  * @brief Ethernet global interrupt.
  */
extern ETH_HandleTypeDef heth;

void ETH_IRQHandler(void)
{
  eth_irq_count++;
  HAL_ETH_IRQHandler(&heth);
}

/**
  * @brief USART3: console input; the RX interrupt feeds app_console's ring.
  */
extern UART_HandleTypeDef huart3;

void USART3_IRQHandler(void)
{
  HAL_UART_IRQHandler(&huart3);
}
