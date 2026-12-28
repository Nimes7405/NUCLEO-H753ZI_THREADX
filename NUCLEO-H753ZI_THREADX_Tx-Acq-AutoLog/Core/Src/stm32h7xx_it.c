/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_it.c
  * @brief   Interrupt handlers for the data logger.
  *
  *   Note what is NOT here: SysTick_Handler. ThreadX supplies it from
  *   tx_initialize_low_level.S so the tick drives _tx_timer_interrupt().
  *
  *   Every priority below stays away from NVIC level 15: the ThreadX port
  *   keeps that level for PendSV (see the bring-up README).
  ******************************************************************************
  */

#include "app_acq.h"
#include "main.h"
#include "app_usb.h"
#include "stm32h7xx_it.h"
#include "tx_api.h"

#include "app_log.h"

extern TIM_HandleTypeDef htim_tick;
extern DMA_HandleTypeDef hdma_adc1;
extern UART_HandleTypeDef huart3;

void NMI_Handler(void)
{
  for (;;) {}
}

void HardFault_Handler(void)
{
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

/**
  * @brief TIM3 update: ADC start-of-conversion trigger.
  */
void TIM3_IRQHandler(void)
{
  app_acq_irq_handler();
}

/**
  * @brief DMA1 stream 1: ADC1 half/full transfer events.
  */
void DMA1_Stream1_IRQHandler(void)
{
  HAL_DMA_IRQHandler(&hdma_adc1);
}

/**
  * @brief USART3: console receive.
  */
void USART3_IRQHandler(void)
{
  HAL_UART_IRQHandler(&huart3);
}

/* HAL callbacks that have no better home. */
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
  * @brief USB OTG_FS interrupt: the USBX device controller driver runs from the
  *        HAL PCD callbacks, so the HAL handler is all that is needed here.
  */
void OTG_FS_IRQHandler(void)
{
  /* Sticky OR of every GINTSTS value seen: the HAL clears the flags as it
     services them, so this is the only way to tell which events ever
     happened (bus reset, enum done, setup packet, ...). */
  uint32_t sts = (uint32_t)USB_OTG_FS->GINTSTS;

  app_usb_irq_sts_seen |= sts;
  if ((sts & (1UL << 12)) != 0U) { app_usb_ev_reset++; }
  if ((sts & (1UL << 13)) != 0U) { app_usb_ev_enumdne++; }
  if ((sts & (1UL << 4)) != 0U) { app_usb_ev_rxflvl++; }
  app_usb_irq_count++;
  HAL_PCD_IRQHandler(&hpcd_USB_FS);
}
