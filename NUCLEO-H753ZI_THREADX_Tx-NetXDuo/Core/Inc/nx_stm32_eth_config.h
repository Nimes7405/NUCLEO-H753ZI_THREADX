#ifndef NX_STM32_ETH_CONFIG_H
#define NX_STM32_ETH_CONFIG_H

/* The ST NetXDuo Ethernet driver reaches the MAC through this handle. Ours is
   initialised by app_eth.c, so the driver must not call nx_eth_init() itself
   (NX_DRIVER_ETH_HW_IP_INIT stays undefined). */
#include "stm32h7xx_hal.h"
#include "lan8742.h"

extern ETH_HandleTypeDef heth;

#define eth_handle  heth

#endif
