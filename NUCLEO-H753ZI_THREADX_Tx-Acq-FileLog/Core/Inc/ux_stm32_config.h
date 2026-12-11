#ifndef UX_STM32_CONFIG_H
#define UX_STM32_CONFIG_H

/* The device controller port is written against the HAL PCD API, so the HAL
   types must be visible before ux_dcd_stm32.h is parsed. */
#include "stm32h7xx_hal.h"

/* OTG_FS exposes four bidirectional endpoints (EP0..EP3). */
#define UX_DCD_STM32_MAX_ED             4

#endif
