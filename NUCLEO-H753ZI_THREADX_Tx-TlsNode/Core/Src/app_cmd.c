/**
  ******************************************************************************
  * @file    Core/Src/app_cmd.c
  * @brief   `net` console: status snapshot, link detail, ping, log toggle.
  ******************************************************************************
  */

#include "app_cmd.h"
#include "app_console.h"
#include "app_crypto.h"
#include "app_dtls.h"
#include "app_eth.h"
#include "app_net.h"
#include "app_stacks.h"
#include "app_tls.h"
#include "main.h"

#include <string.h>

#define CMD_STACK_SIZE  12288U   /* mbedTLS self-tests (ECP/RSA/X.509) run in this thread */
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

static void print_tls(void)
{
  app_tls_stats_t st;

  app_tls_get_stats(&st);
  con_printf("tls: %s port=%lu conns=%lu active=%lu hs_ok=%lu hs_fail=%lu\r\n",
             (st.listening != 0U) ? "listening" : "off",
             (unsigned long)st.port,
             (unsigned long)st.connections,
             (unsigned long)st.active,
             (unsigned long)st.handshakes_ok,
             (unsigned long)st.handshakes_fail);
  con_printf("tls: hs last=%lu ms min=%lu max=%lu  cipher=%s\r\n",
             (unsigned long)(st.hs_last_cycles / (SystemCoreClock / 1000UL)),
             (unsigned long)(st.hs_min_cycles / (SystemCoreClock / 1000UL)),
             (unsigned long)(st.hs_max_cycles / (SystemCoreClock / 1000UL)),
             (st.cipher[0] != '\0') ? st.cipher : "-");
  con_printf("tls: rx=%lu tx=%lu err=%lu last_err=0x%lx client=%lu.%lu.%lu.%lu\r\n",
             (unsigned long)st.rx_bytes,
             (unsigned long)st.tx_bytes,
             (unsigned long)st.errors,
             (unsigned long)st.last_error,
             (unsigned long)((st.last_client >> 24) & 0xFFU),
             (unsigned long)((st.last_client >> 16) & 0xFFU),
             (unsigned long)((st.last_client >> 8) & 0xFFU),
             (unsigned long)(st.last_client & 0xFFU));
}

static void print_dtls(void)
{
  app_dtls_stats_t st;

  app_dtls_get_stats(&st);
  con_printf("dtls: %s port=%lu sess=%lu active=%lu hs_ok=%lu hs_fail=%lu\r\n",
             (st.listening != 0U) ? "listening" : "off",
             (unsigned long)st.port,
             (unsigned long)st.sessions,
             (unsigned long)st.active,
             (unsigned long)st.handshakes_ok,
             (unsigned long)st.handshakes_fail);
  con_printf("dtls: hs last=%lu ms min=%lu max=%lu  cipher=%s\r\n",
             (unsigned long)(st.hs_last_cycles / (SystemCoreClock / 1000UL)),
             (unsigned long)(st.hs_min_cycles / (SystemCoreClock / 1000UL)),
             (unsigned long)(st.hs_max_cycles / (SystemCoreClock / 1000UL)),
             (st.cipher[0] != '\0') ? st.cipher : "-");
  con_printf("dtls: rx=%lu tx=%lu err=%lu last_err=0x%lx client=%lu.%lu.%lu.%lu\r\n",
             (unsigned long)st.rx_bytes,
             (unsigned long)st.tx_bytes,
             (unsigned long)st.errors,
             (unsigned long)st.last_error,
             (unsigned long)((st.last_client >> 24) & 0xFFU),
             (unsigned long)((st.last_client >> 16) & 0xFFU),
             (unsigned long)((st.last_client >> 8) & 0xFFU),
             (unsigned long)(st.last_client & 0xFFU));
}

static void do_crypto(const char *arg)
{
  if ((arg == NULL) || (str_eq(arg, "selftest") != 0))
  {
    if (app_crypto_lock(100U) != 0)
    {
      con_printf("crypto: TLS/DTLS session active, retry when idle\r\n");
      return;
    }
    (void)app_crypto_selftest();
    app_crypto_unlock();
  }
  else if (str_eq(arg, "heap") != 0)
  {
    uint32_t cur = 0U;
    uint32_t peak = 0U;
    uint32_t total = 0U;

    app_crypto_heap(&cur, &peak, &total);
    con_printf("crypto: heap cur=%lu peak=%lu total=%lu\r\n",
               (unsigned long)cur, (unsigned long)peak, (unsigned long)total);
  }
  else
  {
    con_printf("crypto: unknown subcommand '%s' (selftest|heap)\r\n", arg);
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
  con_printf("tls                  TLS server counters, handshake time, cipher\r\n");
  con_printf("dtls                 DTLS server counters, handshake time, cipher\r\n");
  con_printf("crypto [selftest]    run mbedTLS module self-tests (idle TLS only)\r\n");
  con_printf("crypto heap          mbedTLS static heap current/peak/total\r\n");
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
  else if (str_eq(cmd, "tls") != 0)
  {
    print_tls();
  }
  else if (str_eq(cmd, "dtls") != 0)
  {
    print_dtls();
  }
  else if (str_eq(cmd, "crypto") != 0)
  {
    do_crypto(arg);
  }
  else if (str_eq(cmd, "uptime") != 0)
  {
    print_uptime();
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
