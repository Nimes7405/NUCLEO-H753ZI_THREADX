#ifndef APP_ETH_H
#define APP_ETH_H

#include <stdint.h>
#include "stm32h7xx_hal.h"

/*
 * NUCLEO-H753ZI Ethernet: on-board PHY U15 (LAN8742A) behind RMII, RJ45 CN14.
 * The PHY owns the 25 MHz crystal X4 and hands the MCU its 50 MHz RMII_REF_CLK
 * on PA1, so nothing here generates a clock.
 */

extern ETH_HandleTypeDef heth;

/* MAC/DMA configuration plus a PHY scan on MDIO. 0 on success, negative when
   the MAC would not come up or no PHY answered. */
int app_eth_init(void);

/* 1 when the PHY reports link up, 0 otherwise. */
int app_eth_link_up(void);

/* PHY address / identity / link state over the console. */
void app_eth_report(void);

/* ThreadX mutex for the MDIO bus, from tx_application_define(). */
void app_eth_thread_init(void);

/* The MAC address the MAC was programmed with (6 bytes). */
void app_eth_mac(uint8_t mac[6]);

/* Diagnostic: power the PHY down/up through BMCR bit 11.  Used to exercise
   the store-and-forward path without pulling the cable; link returns after
   auto-negotiation (~1-2 s). */
int app_eth_phy_power(int down);

/* How many times ETH_IRQHandler has run. */
extern volatile uint32_t eth_irq_count;

/* Transmit DMA descriptors currently owned by the MAC/driver.  The ST driver
   only has ETH_TX_DESC_CNT (8) of them and frees each one from the IP thread
   after TX-complete, so a sender that queues faster than the wire drains the
   ring can overrun it and lose frames. */
uint32_t app_eth_tx_buffers_in_use(void);

#endif
