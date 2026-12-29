/**
  ******************************************************************************
  * @file    Core/Src/app_net.c
  * @brief   NetXDuo bring-up: packet pool, IP instance on the ST MAC driver,
  *          ARP/ICMP/UDP enabled, PHY link watched from a helper thread.
  *
  *   On a PHY link transition the thread tells the IP layer through
  *   _nx_ip_driver_link_status_event() (NetXDuo 6.1 has no public wrapper and
  *   the ST MAC driver never raises it), so the registered link-status callback
  *   fires and the stack state matches reality again after a cable pull.
  ******************************************************************************
  */

#include "app_net.h"
#include "app_eth.h"
#include "app_stacks.h"
#include "app_watchdog.h"
#include "main.h"

#include "tx_api.h"
#include "nx_api.h"
#include "nx_stm32_eth_driver.h"

#include <string.h>

#define NET_PACKET_PAYLOAD   1536U
#define NET_POOL_PACKETS     32U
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
volatile uint32_t net_dbg_up;
volatile uint32_t net_dbg_echo_rx;
volatile uint32_t net_dbg_echo_tx;
volatile uint32_t net_dbg_link_up_events;
volatile uint32_t net_dbg_link_down_events;
volatile uint32_t net_dbg_stack_link_up;

static void net_thread_entry(ULONG arg);
static void net_echo_thread_entry(ULONG arg);

static void net_link_status_callback(NX_IP *ip_ptr, UINT interface_index, UINT link_up)
{
  (void)ip_ptr;
  (void)interface_index;

  net_dbg_stack_link_up = (link_up != 0U) ? 1U : 0U;
  con_printf("net: stack reports link %s\r\n", (link_up != 0U) ? "up" : "down");
}

void app_net_thread_create(void)
{
  app_stacks_bind(APP_STK_NET, net_thread_stack, sizeof(net_thread_stack));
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

int app_net_status_get(app_net_status_t *st)
{
  ULONG a;
  ULONG b;
  ULONG c;
  ULONG d;
  ULONG e;
  ULONG f;
  ULONG g;
  ULONG h;
  ULONG i;
  ULONG j;
  ULONG k = 0UL;

  if ((st == NULL) || (net_dbg_up == 0U))
  {
    return -1;
  }

  memset(st, 0, sizeof(*st));

  st->ip               = app_net_ip_address();
  st->mask             = APP_NET_NET_MASK;
  st->gateway          = APP_NET_GATEWAY;
  app_eth_mac(st->mac);
  st->phy_link         = app_eth_link_up();
  st->mac_enabled      = (net_dbg_link_up != 0U) ? 1 : 0;
  st->link_up_events   = net_dbg_link_up_events;
  st->link_down_events = net_dbg_link_down_events;
  st->stack_link_up    = net_dbg_stack_link_up;
  st->eth_irq          = eth_irq_count;
  st->echo_port        = NET_ECHO_PORT;
  st->echo_rx          = net_dbg_echo_rx;
  st->echo_tx          = net_dbg_echo_tx;

  if (nx_ip_info_get(&net_ip, &a, &b, &c, &d, &e, &f, &g, &h, &i, &j) == NX_SUCCESS)
  {
    st->ip_tx_pkts     = (uint32_t)a;
    st->ip_tx_bytes    = (uint32_t)b;
    st->ip_rx_pkts     = (uint32_t)c;
    st->ip_rx_bytes    = (uint32_t)d;
    st->ip_invalid     = (uint32_t)e;
    st->ip_rx_dropped  = (uint32_t)f;
    st->ip_csum_errors = (uint32_t)g;
    st->ip_tx_dropped  = (uint32_t)h;
  }

  if (nx_packet_pool_info_get(&net_pool, &a, &b, &c, &d, &e) == NX_SUCCESS)
  {
    st->pool_total             = (uint32_t)a;
    st->pool_free              = (uint32_t)b;
    st->pool_empty_requests    = (uint32_t)c;
    st->pool_empty_suspensions = (uint32_t)d;
    st->pool_invalid_releases  = (uint32_t)e;
  }

  if (nx_arp_info_get(&net_ip, &a, &b, &c, &d, &e, &f, &g, &h) == NX_SUCCESS)
  {
    st->arp_req_sent  = (uint32_t)a;
    st->arp_req_recv  = (uint32_t)b;
    st->arp_resp_sent = (uint32_t)c;
    st->arp_resp_recv = (uint32_t)d;
    st->arp_dynamic   = (uint32_t)e;
    st->arp_static    = (uint32_t)f;
    st->arp_aged      = (uint32_t)g;
    st->arp_invalid   = (uint32_t)h;
  }

  if (nx_udp_info_get(&net_ip, &a, &b, &c, &d, &e, &f, &g) == NX_SUCCESS)
  {
    st->udp_tx_pkts     = (uint32_t)a;
    st->udp_rx_pkts     = (uint32_t)c;
    st->udp_invalid     = (uint32_t)e;
    st->udp_rx_dropped  = (uint32_t)f;
    st->udp_csum_errors = (uint32_t)g;
  }

  if (nx_tcp_info_get(&net_ip, &a, &b, &c, &d, &e, &f, &g, &h, &i, &j, &k) == NX_SUCCESS)
  {
    st->tcp_packets_sent        = (uint32_t)a;
    st->tcp_bytes_sent          = (uint32_t)b;
    st->tcp_packets_received    = (uint32_t)c;
    st->tcp_bytes_received      = (uint32_t)d;
    st->tcp_invalid             = (uint32_t)e;
    st->tcp_rx_dropped          = (uint32_t)f;
    st->tcp_csum_errors         = (uint32_t)g;
    st->tcp_connections         = (uint32_t)h;
    st->tcp_disconnections      = (uint32_t)i;
    st->tcp_connections_dropped = (uint32_t)j;
    st->tcp_retransmits         = (uint32_t)k;
  }

  if (nx_icmp_info_get(&net_ip, &a, &b, &c, &d, &e, &f) == NX_SUCCESS)
  {
    st->icmp_sent        = (uint32_t)a;
    st->icmp_timeouts    = (uint32_t)b;
    st->icmp_rx          = (uint32_t)d;
    st->icmp_csum_errors = (uint32_t)e;
    st->icmp_unhandled   = (uint32_t)f;
  }

  return 0;
}

int app_net_ping(uint32_t host_ip, uint32_t wait_ms, uint32_t *rtt_us,
                 uint32_t *nx_status)
{
  NX_PACKET *response = NX_NULL;
  CHAR       payload[16] = "h753zi-nettools";
  ULONG      wait_ticks;
  uint32_t   t0;
  uint32_t   t1;
  UINT       status;

  if (rtt_us != NULL)    { *rtt_us = 0U; }
  if (nx_status != NULL) { *nx_status = NX_SUCCESS; }
  if (net_dbg_up == 0U)
  {
    return -1;
  }

  wait_ticks = (wait_ms * TX_TIMER_TICKS_PER_SECOND) / 1000U;
  if (wait_ticks == 0U)
  {
    wait_ticks = 1U;
  }

  t0 = DWT->CYCCNT;
  status = nx_icmp_ping(&net_ip, host_ip, payload,
                        (ULONG)(sizeof(payload) - 1U), &response, wait_ticks);
  t1 = DWT->CYCCNT;

  if (nx_status != NULL)
  {
    *nx_status = (uint32_t)status;
  }

  if ((status == NX_SUCCESS) && (response != NX_NULL))
  {
    if (rtt_us != NULL)
    {
      *rtt_us = (t1 - t0) / (SystemCoreClock / 1000000UL);
    }
    nx_packet_release(response);
    return 0;
  }

  if (response != NX_NULL)
  {
    nx_packet_release(response);
  }
  return -1;
}

struct NX_IP_STRUCT *app_net_ip_instance(void)
{
  return (net_dbg_up != 0U) ? (struct NX_IP_STRUCT *)&net_ip : NULL;
}

int app_net_udp_send(struct NX_UDP_SOCKET_STRUCT *socket_ptr, const void *data,
                     uint32_t len, uint32_t dst_ip, uint16_t dst_port)
{
  NX_PACKET *pkt = NX_NULL;
  UINT       status;

  status = nx_packet_allocate(&net_pool, &pkt, NX_UDP_PACKET, NX_NO_WAIT);
  if (status != NX_SUCCESS)
  {
    return (int)status;
  }

  status = nx_packet_data_append(pkt, (VOID *)data, (ULONG)len, &net_pool, NX_NO_WAIT);
  if (status != NX_SUCCESS)
  {
    nx_packet_release(pkt);
    return (int)status;
  }

  status = nx_udp_socket_send((NX_UDP_SOCKET *)socket_ptr, pkt, dst_ip, (UINT)dst_port);
  if (status != NX_SUCCESS)
  {
    nx_packet_release(pkt);
    return (int)status;
  }
  return 0;
}

int app_net_tcp_send(struct NX_TCP_SOCKET_STRUCT *socket_ptr, const void *data,
                     uint32_t len, uint32_t wait_ticks)
{
  NX_PACKET *pkt = NX_NULL;
  UINT       status;

  if ((len == 0U) || (data == NULL))
  {
    return 0;
  }

  status = nx_packet_allocate(&net_pool, &pkt, NX_TCP_PACKET, (ULONG)wait_ticks);
  if (status != NX_SUCCESS)
  {
    return (int)status;
  }

  status = nx_packet_data_append(pkt, (VOID *)data, (ULONG)len, &net_pool,
                                 (ULONG)wait_ticks);
  if (status != NX_SUCCESS)
  {
    nx_packet_release(pkt);
    return (int)status;
  }

  status = nx_tcp_socket_send((NX_TCP_SOCKET *)socket_ptr, pkt, (ULONG)wait_ticks);
  if (status != NX_SUCCESS)
  {
    nx_packet_release(pkt);
    return (int)status;
  }
  return 0;
}

static void net_thread_entry(ULONG arg)
{
  UINT     status;
  ULONG    actual;
  uint32_t step = 1U;
  uint32_t mac_started = 0U;
  uint32_t phy_link = 0U;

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

  net_dbg_init_step = step;     /* 6: TCP (throughput benchmark) */
  status = nx_tcp_enable(&net_ip);
  if (status != NX_SUCCESS) { goto fail; }
  step++;

  net_dbg_init_step = step;     /* 7: link-status callback */
  status = nx_ip_link_status_change_notify_set(&net_ip, net_link_status_callback);
  if (status != NX_SUCCESS) { goto fail; }
  step++;

  net_dbg_init_step = step;     /* 8: UDP echo socket */
  status = nx_udp_socket_create(&net_ip, &net_echo_socket, "udp echo", NX_IP_NORMAL,
                                NX_FRAGMENT_OKAY, NX_IP_TIME_TO_LIVE, 8U);
  if (status != NX_SUCCESS) { goto fail; }

  status = nx_udp_socket_bind(&net_echo_socket, NET_ECHO_PORT, NX_WAIT_FOREVER);
  if (status != NX_SUCCESS) { goto fail; }
  step++;

  app_stacks_bind(APP_STK_ECHO, net_echo_stack, sizeof(net_echo_stack));
  if (tx_thread_create(&net_echo_thread, "echo", net_echo_thread_entry, 0,
                       net_echo_stack, sizeof(net_echo_stack),
                       NET_ECHO_PRIORITY, NET_ECHO_PRIORITY,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    status = NX_NOT_SUCCESSFUL;
    goto fail;
  }
  step++;

  net_dbg_init_step = 0U;       /* init done, now just watching the link */
  net_dbg_up = 1U;

  con_printf("net: NetXDuo up, ip=%lu.%lu.%lu.%lu\r\n",
             (unsigned long)((APP_NET_IP_ADDRESS >> 24) & 0xFFU),
             (unsigned long)((APP_NET_IP_ADDRESS >> 16) & 0xFFU),
             (unsigned long)((APP_NET_IP_ADDRESS >> 8) & 0xFFU),
             (unsigned long)(APP_NET_IP_ADDRESS & 0xFFU));

  for (;;)
  {
    uint32_t up;

    app_hb_mark(APP_HB_NET);
    up = (uint32_t)(app_eth_link_up() != 0);

    if ((mac_started == 0U) && (up != 0U))
    {
      /* nx_ip_create() never issues NX_LINK_ENABLE, and the ST driver only
         accepts it while the PHY reports a link. */
      status = nx_ip_driver_direct_command(&net_ip, NX_LINK_ENABLE, &actual);
      if ((status == NX_SUCCESS) || (status == NX_ALREADY_ENABLED))
      {
        mac_started = 1U;
        phy_link = 1U;
        net_dbg_link_up = 1U;
        net_dbg_link_up_events++;
        net_dbg_stack_link_up = 1U;
        con_printf("net: MAC enabled, link up\r\n");
      }
    }
    else if ((mac_started != 0U) && (up != phy_link))
    {
      phy_link = up;
      net_dbg_link_up = up;
      if (up != 0U)
      {
        net_dbg_link_up_events++;
      }
      else
      {
        net_dbg_link_down_events++;
        /* The peer may have restarted, so drop learned MACs: the next packet
           re-resolves ARP instead of using an entry from the old session. */
        (void)nx_arp_dynamic_entries_invalidate(&net_ip);
      }

      /* Wake the IP thread so the link-status callback runs with the new
         state (it reads the PHY through NX_LINK_GET_STATUS). */
      _nx_ip_driver_link_status_event(&net_ip, 0U);

      con_printf("net: link %s (up=%lu down=%lu)\r\n",
                 (up != 0U) ? "up" : "down",
                 (unsigned long)net_dbg_link_up_events,
                 (unsigned long)net_dbg_link_down_events);
    }

    tx_thread_sleep(1);           /* 10 ms: detect cable/link transitions fast */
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
    app_hb_mark(APP_HB_ECHO);
    if (nx_udp_socket_receive(&net_echo_socket, &pkt, 10) != NX_SUCCESS)
    {
      tx_thread_sleep(1);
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
