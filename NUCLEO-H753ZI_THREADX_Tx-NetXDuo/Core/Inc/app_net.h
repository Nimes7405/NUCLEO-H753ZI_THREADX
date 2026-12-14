#ifndef APP_NET_H
#define APP_NET_H

#include <stdint.h>

/*
 * NetXDuo on the NUCLEO-H753ZI.
 *
 * Static IPv4 address on the same 192.168.1.0/24 LAN as the development PC
 * (PC 192.168.1.3, router 192.168.1.1).  No DHCP client yet.
 */
#define APP_NET_IP_ADDRESS  0xC0A801DCUL   /* 192.168.1.220 */
#define APP_NET_NET_MASK    0xFFFFFF00UL   /* 255.255.255.0 */
#define APP_NET_GATEWAY     0xC0A80101UL   /* 192.168.1.1   */

/* Creates the thread that brings NetXDuo up.  Call from tx_application_define():
   nx_ip_create()/the ST MAC driver must not run before the scheduler starts,
   because the PHY link wait needs the HAL tick. */
void app_net_thread_create(void);

/* 1 once the PHY reports link up and the MAC has been enabled. */
int app_net_link_up(void);

/* Current IPv4 address of the board (host byte order, i.e. 0xC0A801DC). */
uint32_t app_net_ip_address(void);

/* Packets handed to / taken from the IP layer since boot (nx_ip_info_get). */
void app_net_packet_counts(uint32_t *sent, uint32_t *received);

/* 0 while init succeeded (or has not run yet), non-zero driver status on
   failure; net_dbg_init_step is the step that failed. */
extern volatile uint32_t net_dbg_init_rc;
extern volatile uint32_t net_dbg_init_step;
extern volatile uint32_t net_dbg_link_up;

/* UDP echo on port 7: packets received and packets sent back. */
extern volatile uint32_t net_dbg_echo_rx;
extern volatile uint32_t net_dbg_echo_tx;

#endif
