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

/* Snapshot behind `net status`.  Returns 0 once the stack is up, -1 before. */
typedef struct
{
  uint32_t ip;
  uint32_t mask;
  uint32_t gateway;
  uint8_t  mac[6];

  int      phy_link;          /* PHY reports link up */
  int      mac_enabled;       /* NX_LINK_ENABLE accepted */
  uint32_t link_up_events;    /* PHY up transitions since boot */
  uint32_t link_down_events;  /* PHY down transitions since boot */
  uint32_t stack_link_up;     /* last link state the IP thread was told about */
  uint32_t eth_irq;           /* ETH_IRQHandler entries */
  uint32_t echo_port;
  uint32_t echo_rx;
  uint32_t echo_tx;

  uint32_t ip_tx_pkts;
  uint32_t ip_tx_bytes;
  uint32_t ip_rx_pkts;
  uint32_t ip_rx_bytes;
  uint32_t ip_invalid;
  uint32_t ip_rx_dropped;
  uint32_t ip_csum_errors;
  uint32_t ip_tx_dropped;

  uint32_t pool_total;
  uint32_t pool_free;
  uint32_t pool_empty_requests;
  uint32_t pool_empty_suspensions;
  uint32_t pool_invalid_releases;

  uint32_t arp_req_sent;
  uint32_t arp_req_recv;
  uint32_t arp_resp_sent;
  uint32_t arp_resp_recv;
  uint32_t arp_dynamic;
  uint32_t arp_static;
  uint32_t arp_aged;
  uint32_t arp_invalid;

  uint32_t udp_tx_pkts;
  uint32_t udp_rx_pkts;
  uint32_t udp_invalid;
  uint32_t udp_rx_dropped;
  uint32_t udp_csum_errors;

  uint32_t tcp_packets_sent;
  uint32_t tcp_bytes_sent;
  uint32_t tcp_packets_received;
  uint32_t tcp_bytes_received;
  uint32_t tcp_invalid;
  uint32_t tcp_rx_dropped;
  uint32_t tcp_csum_errors;
  uint32_t tcp_connections;
  uint32_t tcp_disconnections;
  uint32_t tcp_connections_dropped;
  uint32_t tcp_retransmits;

  uint32_t icmp_sent;
  uint32_t icmp_timeouts;
  uint32_t icmp_rx;
  uint32_t icmp_csum_errors;
  uint32_t icmp_unhandled;
} app_net_status_t;

int app_net_status_get(app_net_status_t *st);

/* ICMP echo from the board to host_ip (host byte order).  0 on a reply with
   rtt_us filled in (DWT cycles, so it has sub-tick resolution); non-zero on
   timeout/error with nx_status set. */
int app_net_ping(uint32_t host_ip, uint32_t wait_ms, uint32_t *rtt_us,
                 uint32_t *nx_status);

/* For subsystems that put their own socket on the same IP instance (the
   telemetry sender).  NULL until the stack is up. */
struct NX_IP_STRUCT;
struct NX_UDP_SOCKET_STRUCT;
struct NX_IP_STRUCT *app_net_ip_instance(void);

/* Allocate a packet from the shared pool, copy data and send it through the
   given (already bound) UDP socket.  0 on success, the NetXDuo status
   otherwise. */
int app_net_udp_send(struct NX_UDP_SOCKET_STRUCT *socket_ptr, const void *data,
                     uint32_t len, uint32_t dst_ip, uint16_t dst_port);

/* Same for an established TCP socket: allocate a TCP packet, append `len`
   bytes (<= 1460) and queue it on the socket.  `wait_ticks` bounds both the
   pool allocation and the transmit-queue wait.  0 on success, the NetXDuo
   status otherwise; on failure the packet is released. */
struct NX_TCP_SOCKET_STRUCT;
int app_net_tcp_send(struct NX_TCP_SOCKET_STRUCT *socket_ptr, const void *data,
                     uint32_t len, uint32_t wait_ticks);

/* 0 while init succeeded (or has not run yet), non-zero driver status on
   failure; net_dbg_init_step is the step that failed. */
extern volatile uint32_t net_dbg_init_rc;
extern volatile uint32_t net_dbg_init_step;
extern volatile uint32_t net_dbg_link_up;       /* PHY link, 1 = up */
extern volatile uint32_t net_dbg_up;            /* init finished */
extern volatile uint32_t net_dbg_link_up_events;
extern volatile uint32_t net_dbg_link_down_events;
extern volatile uint32_t net_dbg_stack_link_up; /* link state seen by the IP thread */

/* UDP echo on port 7: packets received and packets sent back. */
extern volatile uint32_t net_dbg_echo_rx;
extern volatile uint32_t net_dbg_echo_tx;

#endif
