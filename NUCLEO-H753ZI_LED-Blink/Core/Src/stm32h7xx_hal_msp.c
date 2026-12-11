/**
  ******************************************************************************
  * @file    Core/Src/stm32h7xx_hal_msp.c
  * @brief   HAL MSP (MCU Support Package) initialisation.
  *
  *   This file must stay in the Makefile SRCS list: without it the linker
  *   silently picks HAL's weak empty HAL_MspInit()/_MspInit() stubs, clocks
  *   are never enabled and peripherals stay dead (see skill
  *   stm32h5-baremetal-debug section 1).
  ******************************************************************************
  */

#include "main.h"

void HAL_MspInit(void)
{
  /* Unlike H5, the H7 has no PWR clock gate (PWR is always clocked), so only
     SYSCFG is enabled here - it is required by HAL_SYSCFG_* and EXTI setup. */
  __HAL_RCC_SYSCFG_CLK_ENABLE();
}
