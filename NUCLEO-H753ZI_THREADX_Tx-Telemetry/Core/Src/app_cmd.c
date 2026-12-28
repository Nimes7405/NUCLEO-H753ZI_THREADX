/**
  ******************************************************************************
  * @file    Core/Src/app_cmd.c
  * @brief   `net` console: status snapshot, link detail, ping, log toggle.
  ******************************************************************************
  */

#include "app_cmd.h"
#include "app_acq.h"
#include "app_config.h"
#include "app_console.h"
#include "app_eth.h"
#include "app_net.h"
#include "app_stacks.h"
#include "app_telem.h"
#include "main.h"

#include <string.h>

#define CMD_STACK_SIZE  4096U
#define CMD_PRIORITY    8U

static TX_THREAD cmd_thread;
static uint8_t   cmd_stack[CMD_STACK_SIZE];

volatile uint32_t cmd_count;

static void cmd_thread_entry(ULONG arg);

void app_cmd_thread_init(void)
{
  app_stacks_bind(APP_STK_CONSOLE, cmd_stack, CMD_STACK_SIZE);
  if (tx_thread_create(&cmd_thread, "console", cmd_thread_entry, 0,
                       cmd_stack, CMD_STACK_SIZE, CMD_PRIORITY, CMD_PRIORITY,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
}

static int str_eq(const char *a, const char *b)
{
  return strcmp(a, b) == 0;
}

static uint32_t mask_prefix(uint32_t mask)
{
  uint32_t bits = 0U;

  while ((mask & 0x80000000UL) != 0U)
  {
    bits++;
    mask <<= 1;
  }
  return bits;
}

static int parse_ip(const char *s, uint32_t *out)
{
  uint32_t octet[4] = {0U, 0U, 0U, 0U};
  uint32_t part = 0U;
  uint32_t digits = 0U;

  if ((s == NULL) || (*s == '\0'))
  {
    return -1;
  }

  for (const char *p = s; ; p++)
  {
    if ((*p >= '0') && (*p <= '9'))
    {
      octet[part] = (octet[part] * 10U) + (uint32_t)(*p - '0');
      digits++;
      if ((digits > 3U) || (octet[part] > 255U))
      {
        return -1;
      }
    }
    else if ((*p == '.') || (*p == '\0'))
    {
      if ((digits == 0U) || (part > 3U))
      {
        return -1;
      }
      part++;
      digits = 0U;
      if (*p == '\0')
      {
        break;
      }
      if (part > 3U)
      {
        return -1;
      }
    }
    else
    {
      return -1;
    }
  }

  if (part != 4U)
  {
    return -1;
  }

  *out = (octet[0] << 24) | (octet[1] << 16) | (octet[2] << 8) | octet[3];
  return 0;
}

static void print_status(void)
{
  app_net_status_t st;

  if (app_net_status_get(&st) != 0)
  {
    con_printf("net: stack not up (init rc=0x%lx step=%lu)\r\n",
               (unsigned long)net_dbg_init_rc,
               (unsigned long)net_dbg_init_step);
    return;
  }

  con_printf("net: %s ip=%lu.%lu.%lu.%lu/%lu gw=%lu.%lu.%lu.%lu mac=%02x:%02x:%02x:%02x:%02x:%02x\r\n",
             ((st.mac_enabled != 0) && (st.phy_link != 0)) ? "up" : "wait",
             (unsigned long)((st.ip >> 24) & 0xFFU),
             (unsigned long)((st.ip >> 16) & 0xFFU),
             (unsigned long)((st.ip >> 8) & 0xFFU),
             (unsigned long)(st.ip & 0xFFU),
             (unsigned long)mask_prefix(st.mask),
             (unsigned long)((st.gateway >> 24) & 0xFFU),
             (unsigned long)((st.gateway >> 16) & 0xFFU),
             (unsigned long)((st.gateway >> 8) & 0xFFU),
             (unsigned long)(st.gateway & 0xFFU),
             (unsigned)st.mac[0], (unsigned)st.mac[1], (unsigned)st.mac[2],
             (unsigned)st.mac[3], (unsigned)st.mac[4], (unsigned)st.mac[5]);

  con_printf("link: phy=%s mac=%s stack=%s up=%lu down=%lu irq=%lu\r\n",
             (st.phy_link != 0) ? "up" : "down",
             (st.mac_enabled != 0) ? "up" : "down",
             (st.stack_link_up != 0U) ? "up" : "down",
             (unsigned long)st.link_up_events,
             (unsigned long)st.link_down_events,
             (unsigned long)st.eth_irq);

  con_printf("ip: tx=%lu rx=%lu bytes=%lu/%lu invalid=%lu dropped=%lu csum_err=%lu tx_dropped=%lu\r\n",
             (unsigned long)st.ip_tx_pkts,
             (unsigned long)st.ip_rx_pkts,
             (unsigned long)st.ip_tx_bytes,
             (unsigned long)st.ip_rx_bytes,
             (unsigned long)st.ip_invalid,
             (unsigned long)st.ip_rx_dropped,
             (unsigned long)st.ip_csum_errors,
             (unsigned long)st.ip_tx_dropped);

  con_printf("pool: free=%lu/%lu empty_req=%lu empty_susp=%lu invalid_rel=%lu\r\n",
             (unsigned long)st.pool_free,
             (unsigned long)st.pool_total,
             (unsigned long)st.pool_empty_requests,
             (unsigned long)st.pool_empty_suspensions,
             (unsigned long)st.pool_invalid_releases);

  con_printf("arp: req_tx=%lu req_rx=%lu resp_tx=%lu resp_rx=%lu dynamic=%lu static=%lu aged=%lu invalid=%lu\r\n",
             (unsigned long)st.arp_req_sent,
             (unsigned long)st.arp_req_recv,
             (unsigned long)st.arp_resp_sent,
             (unsigned long)st.arp_resp_recv,
             (unsigned long)st.arp_dynamic,
             (unsigned long)st.arp_static,
             (unsigned long)st.arp_aged,
             (unsigned long)st.arp_invalid);

  con_printf("udp: tx=%lu rx=%lu invalid=%lu dropped=%lu csum_err=%lu echo=%lu/%lu port=%lu\r\n",
             (unsigned long)st.udp_tx_pkts,
             (unsigned long)st.udp_rx_pkts,
             (unsigned long)st.udp_invalid,
             (unsigned long)st.udp_rx_dropped,
             (unsigned long)st.udp_csum_errors,
             (unsigned long)st.echo_rx,
             (unsigned long)st.echo_tx,
             (unsigned long)st.echo_port);

  con_printf("icmp: sent=%lu rx=%lu timeouts=%lu csum_err=%lu unhandled=%lu\r\n",
             (unsigned long)st.icmp_sent,
             (unsigned long)st.icmp_rx,
             (unsigned long)st.icmp_timeouts,
             (unsigned long)st.icmp_csum_errors,
             (unsigned long)st.icmp_unhandled);

  app_stacks_report();

  con_printf("uptime: %lu s (ticks=%lu, tick=%lu Hz)\r\n",
             (unsigned long)(tx_time_get() / TX_TIMER_TICKS_PER_SECOND),
             (unsigned long)tx_time_get(),
             (unsigned long)TX_TIMER_TICKS_PER_SECOND);
}

static void print_link(void)
{
  app_eth_report();
  con_printf("link: up=%lu down=%lu stack=%s irq=%lu\r\n",
             (unsigned long)net_dbg_link_up_events,
             (unsigned long)net_dbg_link_down_events,
             (net_dbg_stack_link_up != 0U) ? "up" : "down",
             (unsigned long)eth_irq_count);
}

static void do_ping(const char *arg)
{
  uint32_t ip;
  uint32_t rtt_us = 0U;
  uint32_t rc = 0U;

  if (parse_ip(arg, &ip) != 0)
  {
    con_printf("usage: net ping A.B.C.D\r\n");
    return;
  }

  con_printf("ping %lu.%lu.%lu.%lu\r\n",
             (unsigned long)((ip >> 24) & 0xFFU),
             (unsigned long)((ip >> 16) & 0xFFU),
             (unsigned long)((ip >> 8) & 0xFFU),
             (unsigned long)(ip & 0xFFU));

  if (app_net_ping(ip, 1000U, &rtt_us, &rc) == 0)
  {
    con_printf("ping: reply rtt=%lu us\r\n", (unsigned long)rtt_us);
  }
  else
  {
    con_printf("ping: no reply (rc=0x%lx)\r\n", (unsigned long)rc);
  }
}

static void do_log(const char *arg)
{
  if ((arg != NULL) && (str_eq(arg, "on") != 0))
  {
    monitor_log_on = 1U;
  }
  else if ((arg != NULL) && (str_eq(arg, "off") != 0))
  {
    monitor_log_on = 0U;
  }
  con_printf("log: %s\r\n", (monitor_log_on != 0U) ? "on" : "off");
}

static void print_acq(void)
{
  app_acq_stats_t st;

  app_acq_get_stats(&st);

  con_printf("acq: running=%lu windows=%lu samples=%lu rate=%lu Hz ch=%lu\r\n",
             (unsigned long)st.running,
             (unsigned long)st.windows,
             (unsigned long)st.samples,
             (unsigned long)st.rate_hz,
             (unsigned long)st.channels);
  con_printf("acq: samples_dropped=%lu windows_dropped=%lu windows_queued=%lu trig=%lu\r\n",
             (unsigned long)st.samples_dropped,
             (unsigned long)st.windows_dropped,
             (unsigned long)st.windows_queued,
             (unsigned long)st.tim_triggers);
}

static void do_acq(const char *arg)
{
  if ((arg != NULL) && (str_eq(arg, "start") != 0))
  {
    int rc = app_acq_start();
    con_printf("acq start rc=%d\r\n", rc);
  }
  else if ((arg != NULL) && (str_eq(arg, "stop") != 0))
  {
    app_acq_stop();
    con_printf("acq stopped\r\n");
    print_acq();
  }
  else if ((arg == NULL) || (str_eq(arg, "status") != 0))
  {
    print_acq();
  }
  else
  {
    con_printf("usage: acq [start|stop|status]\r\n");
  }
}

static void print_telem(void)
{
  app_telem_stats_t st;
  app_acq_stats_t   acq;

  app_telem_get_stats(&st);
  app_acq_get_stats(&acq);

  con_printf("telem: running=%lu socket=%s dest=%lu.%lu.%lu.%lu:%lu\r\n",
             (unsigned long)st.running,
             (st.socket_up != 0U) ? "up" : "down",
             (unsigned long)((st.dest_ip >> 24) & 0xFFU),
             (unsigned long)((st.dest_ip >> 16) & 0xFFU),
             (unsigned long)((st.dest_ip >> 8) & 0xFFU),
             (unsigned long)(st.dest_ip & 0xFFU),
             (unsigned long)st.dest_port);
  con_printf("telem: windows=%lu chunks=%lu bytes=%lu errors=%lu last=0x%lx seq=%lu\r\n",
             (unsigned long)st.windows,
             (unsigned long)st.chunks,
             (unsigned long)st.bytes,
             (unsigned long)st.errors,
             (unsigned long)st.last_status,
             (unsigned long)st.seq);
  con_printf("telem: acq_windows=%lu windows_dropped=%lu\r\n",
             (unsigned long)acq.windows,
             (unsigned long)acq.windows_dropped);
}

static int parse_u32(const char *s, uint32_t *out)
{
  uint32_t v = 0U;
  uint32_t digits = 0U;

  if ((s == NULL) || (*s == '\0'))
  {
    return -1;
  }
  for (const char *p = s; *p != '\0'; p++)
  {
    if ((*p < '0') || (*p > '9'))
    {
      return -1;
    }
    v = (v * 10U) + (uint32_t)(*p - '0');
    digits++;
    if ((digits > 5U) || (v > 65535U))
    {
      return -1;
    }
  }
  *out = v;
  return 0;
}

static void do_telem(char *arg, char *arg2, char *arg3)
{
  if ((arg == NULL) || (str_eq(arg, "status") != 0))
  {
    print_telem();
  }
  else if (str_eq(arg, "start") != 0)
  {
    if (app_telem_running() != 0)
    {
      con_printf("telem already running\r\n");
    }
    else
    {
      app_telem_start();
      con_printf("telem started\r\n");
    }
  }
  else if (str_eq(arg, "stop") != 0)
  {
    app_telem_stop();
    con_printf("telem stopped\r\n");
    print_telem();
  }
  else if (str_eq(arg, "dest") != 0)
  {
    uint32_t ip = 0U;
    uint32_t port = 0U;
    app_telem_stats_t st;

    if (parse_ip(arg2, &ip) != 0)
    {
      con_printf("usage: telem dest A.B.C.D [port]\r\n");
      return;
    }
    app_telem_get_stats(&st);
    port = st.dest_port;
    if ((arg3 != NULL) && (parse_u32(arg3, &port) != 0))
    {
      con_printf("usage: telem dest A.B.C.D [port]\r\n");
      return;
    }
    app_telem_set_dest(ip, port);
    con_printf("telem dest %lu.%lu.%lu.%lu:%lu\r\n",
               (unsigned long)((ip >> 24) & 0xFFU),
               (unsigned long)((ip >> 16) & 0xFFU),
               (unsigned long)((ip >> 8) & 0xFFU),
               (unsigned long)(ip & 0xFFU),
               (unsigned long)port);
  }
  else
  {
    con_printf("telem: unknown subcommand '%s' (type 'help')\r\n", arg);
  }
}

static void print_help(void)
{
  /* one line per call: con_printf() truncates at CON_LINE_MAX */
  con_printf("help                 this text\r\n");
  con_printf("net [status]         IP/link/packet/pool/ARP/ICMP/stack snapshot\r\n");
  con_printf("net link             PHY registers, speed and link transition counters\r\n");
  con_printf("net ping A.B.C.D     ICMP echo from the board\r\n");
  con_printf("net log on|off       periodic 1 s status line\r\n");
  con_printf("acq [status]         4-channel 10 kHz capture counters\r\n");
  con_printf("acq start|stop       start/stop capture (A0..A3, 500-frame windows)\r\n");
  con_printf("telem [status]       UDP window stream state\r\n");
  con_printf("telem start|stop     start/stop streaming to the PC\r\n");
  con_printf("telem dest A.B.C.D [port]  set the destination (default 192.168.1.3:5005)\r\n");
  con_printf("threads              thread stack high-water marks\r\n");
  con_printf("uptime               seconds since boot\r\n");
}

static void print_uptime(void)
{
  con_printf("uptime: %lu s (ticks=%lu, tick=%lu Hz)\r\n",
             (unsigned long)(tx_time_get() / TX_TIMER_TICKS_PER_SECOND),
             (unsigned long)tx_time_get(),
             (unsigned long)TX_TIMER_TICKS_PER_SECOND);
}

static void console_dispatch(char *line)
{
  char *cmd  = strtok(line, " \t");
  char *arg  = strtok(NULL, " \t");
  char *arg2 = strtok(NULL, " \t");
  char *arg3 = strtok(NULL, " \t");

  if (cmd == NULL)
  {
    return;
  }

  cmd_count++;

  if ((str_eq(cmd, "help") != 0) || (str_eq(cmd, "?") != 0))
  {
    print_help();
  }
  else if (str_eq(cmd, "threads") != 0)
  {
    app_stacks_report();
  }
  else if (str_eq(cmd, "uptime") != 0)
  {
    print_uptime();
  }
  else if (str_eq(cmd, "acq") != 0)
  {
    do_acq(arg);
  }
  else if (str_eq(cmd, "telem") != 0)
  {
    do_telem(arg, arg2, arg3);
  }
  else if (str_eq(cmd, "net") != 0)
  {
    if ((arg == NULL) || (str_eq(arg, "status") != 0))
    {
      print_status();
    }
    else if (str_eq(arg, "link") != 0)
    {
      print_link();
    }
    else if (str_eq(arg, "ping") != 0)
    {
      do_ping(arg2);
    }
    else if (str_eq(arg, "log") != 0)
    {
      do_log(arg2);
    }
    else
    {
      con_printf("net: unknown subcommand '%s' (type 'help')\r\n", arg);
    }
  }
  else
  {
    con_printf("unknown command '%s' (type 'help')\r\n", cmd);
  }
}

static void cmd_thread_entry(ULONG arg)
{
  char line[160];

  (void)arg;

  con_printf("net console ready\r\n");
  con_printf("type 'help' for commands\r\n> ");

  for (;;)
  {
    if (app_console_get_line(line, sizeof(line)) != 0)
    {
      console_dispatch(line);
      con_printf("> ");
    }
    tx_thread_sleep(1);           /* 10 ms */
  }
}
