/**
  ******************************************************************************
  * @file    Core/Src/app_net.c
  * @brief   NetXDuo bring-up: packet pool, IP instance on the ST MAC driver,
  *          ARP/ICMP/UDP enabled, PHY link watched from a helper thread.
  ******************************************************************************
  */

#include "app_net.h"
#include "app_eth.h"
#include "main.h"

#include "tx_api.h"
#include "nx_api.h"
#include "nx_stm32_eth_driver.h"

#define NET_PACKET_PAYLOAD   1536U
#define NET_POOL_PACKETS     24U
#define NET_POOL_BYTES       ((NET_PACKET_PAYLOAD + sizeof(NX_PACKET)) * NET_POOL_PACKETS)
#define NET_ARP_BYTES        1024U
#define NET_IP_STACK_BYTES   4096U
#define NET_THREAD_STACK     3072U

#define NET_IP_PRIORITY      9U
#define NET_THREAD_PRIORITY  25U

/* UDP echo: anything sent to this port comes straight back. */
#define NET_ECHO_PORT        7U
#define NET_ECHO_STACK       2048U
#define NET_ECHO_PRIORITY    15U

static NX_IP          net_ip;
static NX_PACKET_POOL net_pool;
static ULONG          net_pool_mem[NET_POOL_BYTES / 4U];
static ULONG          net_arp_mem[NET_ARP_BYTES / 4U];
static ULONG          net_ip_stack[NET_IP_STACK_BYTES / 4U];

static TX_THREAD      net_thread;
static uint8_t        net_thread_stack[NET_THREAD_STACK];

static NX_UDP_SOCKET  net_echo_socket;
static TX_THREAD      net_echo_thread;
static uint8_t        net_echo_stack[NET_ECHO_STACK];

volatile uint32_t net_dbg_init_rc;
volatile uint32_t net_dbg_init_step;
volatile uint32_t net_dbg_link_up;
volatile uint32_t net_dbg_echo_rx;
volatile uint32_t net_dbg_echo_tx;

static void net_thread_entry(ULONG arg);
static void net_echo_thread_entry(ULONG arg);

void app_net_thread_create(void)
{
  if (tx_thread_create(&net_thread, "net", net_thread_entry, 0,
                       net_thread_stack, sizeof(net_thread_stack),
                       NET_THREAD_PRIORITY, NET_THREAD_PRIORITY,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
}

int app_net_link_up(void)
{
  return net_dbg_link_up != 0U;
}

uint32_t app_net_ip_address(void)
{
  return (uint32_t)net_ip.nx_ip_address;
}

void app_net_packet_counts(uint32_t *sent, uint32_t *received)
{
  ULONG tx = 0U;
  ULONG rx = 0U;

  (void)nx_ip_info_get(&net_ip, &tx, NX_NULL, &rx, NX_NULL, NX_NULL, NX_NULL,
                       NX_NULL, NX_NULL, NX_NULL, NX_NULL);

  *sent = (uint32_t)tx;
  *received = (uint32_t)rx;
}

static void net_thread_entry(ULONG arg)
{
  UINT     status;
  ULONG    actual;
  uint32_t step = 1U;
  uint32_t mac_started = 0U;

  (void)arg;

  nx_system_initialize();

  net_dbg_init_step = step;     /* 1: packet pool */
  status = nx_packet_pool_create(&net_pool, "netx pool", NET_PACKET_PAYLOAD,
                                 net_pool_mem, sizeof(net_pool_mem));
  if (status != NX_SUCCESS) { goto fail; }
  step++;

  net_dbg_init_step = step;     /* 2: IP instance + ST MAC driver */
  status = nx_ip_create(&net_ip, "h753zi", APP_NET_IP_ADDRESS, APP_NET_NET_MASK,
                        &net_pool, nx_stm32_eth_driver, (VOID *)net_ip_stack,
                        sizeof(net_ip_stack), NET_IP_PRIORITY);
  if (status != NX_SUCCESS) { goto fail; }
  step++;

  net_dbg_init_step = step;     /* 3: ARP cache */
  status = nx_arp_enable(&net_ip, (VOID *)net_arp_mem, sizeof(net_arp_mem));
  if (status != NX_SUCCESS) { goto fail; }
  step++;

  net_dbg_init_step = step;     /* 4: ICMP */
  status = nx_icmp_enable(&net_ip);
  if (status != NX_SUCCESS) { goto fail; }
  step++;

  net_dbg_init_step = step;     /* 5: UDP */
  status = nx_udp_enable(&net_ip);
  if (status != NX_SUCCESS) { goto fail; }
  step++;

  net_dbg_init_step = 6U;       /* 6: UDP echo socket */
  status = nx_udp_socket_create(&net_ip, &net_echo_socket, "udp echo", NX_IP_NORMAL,
                                NX_FRAGMENT_OKAY, NX_IP_TIME_TO_LIVE, 8U);
  if (status != NX_SUCCESS) { goto fail; }

  status = nx_udp_socket_bind(&net_echo_socket, NET_ECHO_PORT, NX_WAIT_FOREVER);
  if (status != NX_SUCCESS) { goto fail; }
  step = 7U;

  if (tx_thread_create(&net_echo_thread, "echo", net_echo_thread_entry, 0,
                       net_echo_stack, sizeof(net_echo_stack),
                       NET_ECHO_PRIORITY, NET_ECHO_PRIORITY,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    status = NX_NOT_SUCCESSFUL;
    goto fail;
  }
  step = 8U;

  net_dbg_init_step = 0U;       /* init done, now just watching the link */

  con_printf("net: NetXDuo up, ip=%lu.%lu.%lu.%lu\r\n",
             (unsigned long)((APP_NET_IP_ADDRESS >> 24) & 0xFFU),
             (unsigned long)((APP_NET_IP_ADDRESS >> 16) & 0xFFU),
             (unsigned long)((APP_NET_IP_ADDRESS >> 8) & 0xFFU),
             (unsigned long)(APP_NET_IP_ADDRESS & 0xFFU));

  for (;;)
  {
    uint32_t up = (uint32_t)(app_eth_link_up() != 0);

    if ((mac_started == 0U) && (up != 0U))
    {
      /* nx_ip_create() never issues NX_LINK_ENABLE, and the ST driver only
         accepts it while the PHY reports a link. */
      status = nx_ip_driver_direct_command(&net_ip, NX_LINK_ENABLE, &actual);
      if ((status == NX_SUCCESS) || (status == NX_ALREADY_ENABLED))
      {
        mac_started = 1U;
        net_dbg_link_up = 1U;
        con_printf("net: MAC enabled, link up\r\n");
      }
    }

    if ((net_dbg_link_up != up) && (mac_started != 0U))
    {
      net_dbg_link_up = up;
      con_printf("net: link %s\r\n", (up != 0U) ? "up" : "down");
    }

    tx_thread_sleep(20);          /* 200 ms */
  }

fail:
  net_dbg_init_rc   = (uint32_t)status;
  net_dbg_init_step = step;
  con_printf("net: init failed at step %lu, status=0x%lx\r\n",
             (unsigned long)step, (unsigned long)status);
  for (;;)
  {
    tx_thread_sleep(1000);
  }
}

static void net_echo_thread_entry(ULONG arg)
{
  NX_PACKET *pkt;
  ULONG      src_ip;
  UINT       protocol;
  UINT       src_port;
  UINT       if_index;

  (void)arg;

  for (;;)
  {
    if (nx_udp_socket_receive(&net_echo_socket, &pkt, NX_WAIT_FOREVER) != NX_SUCCESS)
    {
      continue;
    }
    net_dbg_echo_rx++;

    if ((nx_udp_packet_info_extract(pkt, &src_ip, &protocol, &src_port, &if_index) == NX_SUCCESS) &&
        (nx_udp_socket_send(&net_echo_socket, pkt, src_ip, src_port) == NX_SUCCESS))
    {
      net_dbg_echo_tx++;
      continue;               /* the stack owns the packet now */
    }

    nx_packet_release(pkt);
  }
}

