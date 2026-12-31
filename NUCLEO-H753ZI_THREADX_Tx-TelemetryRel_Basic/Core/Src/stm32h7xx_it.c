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
#include "app_acq.h"
#include "app_eth.h"
#include "app_fault.h"
#include "stm32h7xx_it.h"
#include "tx_api.h"

extern TIM_HandleTypeDef htim_tick;
extern DMA_HandleTypeDef hdma_adc1;

void NMI_Handler(void)
{
  for (;;) {}
}

static inline __attribute__((always_inline)) uint32_t fault_exc_return(void)
{
  uint32_t lr;

  __asm volatile ("mov %0, lr" : "=r"(lr));
  return lr;
}

/* EXC_RETURN must be captured in the handler entry itself: a C helper that
   reads LR after the prologue would see its own return address instead. */
static void fault_handler_common(uint32_t exc_return, const char *tag)
{
  uint32_t *sp;

  __disable_irq();

  sp = (uint32_t *)(((exc_return & 0x4U) != 0U) ? __get_PSP() : __get_MSP());

  /* Record into the backup domain first (no locks or allocations); the IWDG
     is left unfed below and completes the reset with the cause preserved. */
  app_fault_record_hardfault(sp);

  con_raw("\r\n!");
  con_raw(tag);
  con_raw("\r\n");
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

void HardFault_Handler(void)
{
  uint32_t lr = fault_exc_return();
  fault_handler_common(lr, "HARDFAULT");
}

void MemManage_Handler(void)
{
  uint32_t lr = fault_exc_return();
  fault_handler_common(lr, "MEMMANAGE");
}

void BusFault_Handler(void)
{
  uint32_t lr = fault_exc_return();
  fault_handler_common(lr, "BUSFAULT");
}

void UsageFault_Handler(void)
{
  uint32_t lr = fault_exc_return();
  fault_handler_common(lr, "USAGEFAULT");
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
  * @brief TIM3 update: ADC1 start-of-conversion trigger (10 kHz).
  */
void TIM3_IRQHandler(void)
{
  app_acq_irq_handler();
}

/**
  * @brief DMA1 stream 1: ADC1 half / full transfer events.
  */
void DMA1_Stream1_IRQHandler(void)
{
  HAL_DMA_IRQHandler(&hdma_adc1);
}

void HAL_ADC_ConvHalfCpltCallback(ADC_HandleTypeDef *hadc)
{
  if (hadc->Instance == ADC1)
  {
    app_acq_dma_event(1);
  }
}

void HAL_ADC_ConvCpltCallback(ADC_HandleTypeDef *hadc)
{
  if (hadc->Instance == ADC1)
  {
    app_acq_dma_event(0);
  }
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
