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
#include "app_fault.h"
#include "app_fxsd.h"
#include "app_info.h"
#include "app_net.h"
#include "app_nvm.h"
#include "app_rtc.h"
#include "app_sdspi.h"
#include "app_sfbuf.h"
#include "app_stacks.h"
#include "app_tcpbench.h"
#include "app_telem.h"
#include "app_watchdog.h"
#include "main.h"

#include <stdio.h>
#include <string.h>

#define CMD_STACK_SIZE  4096U
#define CMD_PRIORITY    8U

static TX_THREAD cmd_thread;
static uint8_t   cmd_stack[CMD_STACK_SIZE];

volatile uint32_t cmd_count;

static void cmd_thread_entry(ULONG arg);
static int parse_u32(const char *s, uint32_t *out);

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

  con_printf("tcp: tx=%lu pkts/%lu B rx=%lu pkts/%lu B conn=%lu disc=%lu invalid=%lu dropped=%lu csum_err=%lu\r\n",
             (unsigned long)st.tcp_packets_sent,
             (unsigned long)st.tcp_bytes_sent,
             (unsigned long)st.tcp_packets_received,
             (unsigned long)st.tcp_bytes_received,
             (unsigned long)st.tcp_connections,
             (unsigned long)st.tcp_disconnections,
             (unsigned long)st.tcp_invalid,
             (unsigned long)st.tcp_rx_dropped,
             (unsigned long)st.tcp_csum_errors);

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
  con_printf("telem: buf=%s buffered=%lu replayed=%lu pending=%lu drops=%lu\r\n",
             (st.buffer_enabled != 0U) ? "on" : "off",
             (unsigned long)st.buffered,
             (unsigned long)st.replayed,
             (unsigned long)st.buffer_pending,
             (unsigned long)st.buffer_drops);
}

static void print_sf(void)
{
  app_sfbuf_stats_t sf;

  app_sfbuf_get_stats(&sf);
  con_printf("sf: mounted=%lu ready=%lu head=%lu tail=%lu pending=%lu\r\n",
             (unsigned long)sf.mounted, (unsigned long)sf.ready,
             (unsigned long)sf.head_file, (unsigned long)sf.tail_file,
             (unsigned long)sf.records_pending);
  con_printf("sf: stored=%lu forwarded=%lu bad=%lu errors=%lu bytes=%lu/%lu\r\n",
             (unsigned long)sf.records_stored,
             (unsigned long)sf.records_forwarded,
             (unsigned long)sf.records_bad,
             (unsigned long)sf.errors,
             (unsigned long)sf.bytes_stored,
             (unsigned long)sf.bytes_forwarded);
}

static void do_sf(const char *arg)
{
  if ((arg != NULL) && (str_eq(arg, "clear") != 0))
  {
    int rc = app_sfbuf_clear();
    con_printf("sf clear rc=%d\r\n", rc);
  }
  print_sf();
}

static void do_nvm(const char *arg)
{
  if ((arg != NULL) && (str_eq(arg, "reset") != 0))
  {
    int rc = app_nvm_erase();
    app_nvm_params_t params;

    con_printf("nvm reset rc=%d\r\n", rc);
    app_nvm_current(&params);
    app_telem_set_dest(params.dest_ip, params.dest_port);
    app_telem_set_buffer(((params.flags & APP_NVM_FLAG_BUF_ENABLE) != 0U) ? 1 : 0);
    app_telem_set_autostart(((params.flags & APP_NVM_FLAG_AUTOSTART) != 0U) ? 1 : 0);
  }
  app_nvm_report();
}

/* Flash map, the same in both banks: image slot sectors 0..5
   (0x08000000..0x080BFFFF), parameter NVM sectors 6/7. SWAP_BANK exchanges
   the two banks, so the other bank's image must be bootable at 0x08000000
   before it can be activated. */
#define SWAP_OTHER_BANK   0x08100000UL
#define SWAP_SLOT_END     0x080C0000UL
#define SWAP_SP_START     0x24000000UL
#define SWAP_SP_END       0x24080000UL

static int swap_other_image_ok(void)
{
  const volatile uint32_t *vt = (const volatile uint32_t *)(uintptr_t)SWAP_OTHER_BANK;
  uint32_t sp;
  uint32_t rv;

  SCB_InvalidateDCache_by_Addr((void *)(uintptr_t)SWAP_OTHER_BANK, 32);
  sp = vt[0];
  rv = vt[1];
  if ((sp < SWAP_SP_START) || (sp > SWAP_SP_END) || ((sp & 0x7U) != 0U))
  {
    return 0;
  }
  return (((rv & 1U) != 0U) && (rv >= 0x08000000UL) && (rv < SWAP_SLOT_END)) ? 1 : 0;
}

static void do_swap(const char *arg)
{
  const volatile uint32_t *vt = (const volatile uint32_t *)(uintptr_t)SWAP_OTHER_BANK;
  uint32_t cur = ((FLASH->OPTCR & FLASH_OPTCR_SWAP_BANK) != 0U) ? 1U : 0U;
  int other_ok = swap_other_image_ok();
  uint32_t want;
  FLASH_OBProgramInitTypeDef ob;
  HAL_StatusTypeDef hs;

  if ((arg == NULL) || (str_eq(arg, "status") != 0))
  {
    con_printf("swap: SWAP_BANK=%lu active=physical bank %lu other @ 0x08100000\r\n",
               (unsigned long)cur, (unsigned long)(cur + 1U));
    con_printf("swap: other vector sp=0x%08lx reset=0x%08lx plausible=%d\r\n",
               (unsigned long)vt[0], (unsigned long)vt[1], other_ok);
    con_printf("swap: slot 0x08000000..0x080BFFFF, nvm 0x080C0000/0x080E0000+0x081C0000/0x081E0000\r\n");
    return;
  }
  if (str_eq(arg, "on") != 0)
  {
    want = 1U;
  }
  else if (str_eq(arg, "off") != 0)
  {
    want = 0U;
  }
  else
  {
    con_printf("usage: swap [status|on|off]\r\n");
    return;
  }
  if (want == cur)
  {
    con_printf("swap: already %s\r\n", arg);
    return;
  }
  if (other_ok == 0)
  {
    con_printf("swap: refused, no plausible vector table at 0x08100000\r\n");
    return;
  }

  memset(&ob, 0, sizeof(ob));
  ob.OptionType = OPTIONBYTE_USER;
  ob.USERType = OB_USER_SWAP_BANK;
  ob.USERConfig = (want != 0U) ? OB_SWAP_BANK_ENABLE : OB_SWAP_BANK_DISABLE;
  HAL_FLASH_OB_Unlock();
  hs = HAL_FLASHEx_OBProgram(&ob);
  if (hs == HAL_OK)
  {
    hs = HAL_FLASH_OB_Launch();
  }
  HAL_FLASH_OB_Lock();
  con_printf("swap: SWAP_BANK_OPT=%lu rc=%d, resetting\r\n", (unsigned long)want, (int)hs);
  if (hs == HAL_OK)
  {
    HAL_Delay(50);
    NVIC_SystemReset();
  }
}

static void do_rtc(const char *arg, const char *arg2, const char *arg3)
{
  if ((arg != NULL) && (str_eq(arg, "set") != 0))
  {
    char when[32];

    if (arg2 == NULL)
    {
      con_printf("usage: rtc set YYYY-MM-DD HH:MM:SS\r\n");
      return;
    }
    snprintf(when, sizeof(when), "%s %s", arg2,
             (arg3 != NULL) ? arg3 : "00:00:00");
    int rc = app_rtc_set_from_string(when);
    if (rc == 0)
    {
      char now[24];
      app_rtc_format(now, sizeof(now));
      con_printf("rtc set to %s (unix=%lu)\r\n", now,
                 (unsigned long)app_rtc_unix_epoch());
    }
    else
    {
      con_printf("rtc set rc=%d (want YYYY-MM-DD HH:MM:SS)\r\n", rc);
    }
    return;
  }
  if ((arg != NULL) && (str_eq(arg, "status") != 0))
  {
    app_rtc_report();
    return;
  }
  if (arg != NULL)
  {
    con_printf("usage: rtc | rtc set YYYY-MM-DD HH:MM:SS\r\n");
    return;
  }
  app_rtc_report();
}

static void do_sd(const char *arg, const char *arg2)
{
  if ((arg == NULL) || (str_eq(arg, "status") != 0))
  {
    con_printf("sd: ready=%d blocks=%lu addressing=%s\r\n",
               app_sdspi_ready(), (unsigned long)app_sdspi_blocks(),
               (app_sdspi_block_addressed() != 0U) ? "block" : "byte");
    app_sdspi_info();
    app_sdspi_pins();
    app_sdspi_miso();
    app_fxsd_report();
  }
  else if (str_eq(arg, "mount") != 0)
  {
    int rc = app_fxsd_mount();
    con_printf("sd mount rc=%d\r\n", rc);
    if (rc == 0)
    {
      app_fxsd_report();
      app_sfbuf_on_mount();
      (void)app_fault_log_to_sd();
    }
  }
  else if (str_eq(arg, "format") != 0)
  {
    uint32_t sectors = APP_FXSD_FORMAT_SECTORS_DEFAULT;
    int rc;

    if ((arg2 != NULL) && (parse_u32(arg2, &sectors) != 0))
    {
      con_printf("usage: sd format [sectors]\r\n");
      return;
    }
    rc = app_fxsd_format(sectors);
    con_printf("sd format %lu sectors rc=%d\r\n", (unsigned long)sectors, rc);
    if (rc == 0)
    {
      app_fxsd_report();
      app_sfbuf_on_mount();
      (void)app_fault_log_to_sd();
    }
  }
  else
  {
    con_printf("usage: sd [status|mount|format [sectors]]\r\n");
  }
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
    if (digits > 9U)
    {
      return -1;
    }
  }
  *out = v;
  return 0;
}

static uint32_t telem_nvm_flags(void)
{
  uint32_t flags = 0U;

  if (app_telem_buffer_enabled() != 0)
  {
    flags |= APP_NVM_FLAG_BUF_ENABLE;
  }
  if (app_telem_autostart_enabled() != 0)
  {
    flags |= APP_NVM_FLAG_AUTOSTART;
  }
  return flags;
}

static int telem_save_nvm(void)
{
  app_telem_stats_t st;
  app_nvm_params_t params;

  app_telem_get_stats(&st);
  params.dest_ip = st.dest_ip;
  params.dest_port = st.dest_port;
  params.flags = telem_nvm_flags();
  return app_nvm_save(&params);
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
    if ((port == 0U) || (port > 65535U))
    {
      con_printf("usage: telem dest A.B.C.D [port] (port 1..65535)\r\n");
      return;
    }
    app_telem_set_dest(ip, port);
    {
      app_nvm_params_t params;

      params.dest_ip = ip;
      params.dest_port = port;
      params.flags = telem_nvm_flags();
      int rc = app_nvm_save(&params);
      con_printf("telem dest %lu.%lu.%lu.%lu:%lu (nvm rc=%d)\r\n",
                 (unsigned long)((ip >> 24) & 0xFFU),
                 (unsigned long)((ip >> 16) & 0xFFU),
                 (unsigned long)((ip >> 8) & 0xFFU),
                 (unsigned long)(ip & 0xFFU),
                 (unsigned long)port, rc);
    }
  }
  else if (str_eq(arg, "buffer") != 0)
  {
    if ((arg2 != NULL) && ((str_eq(arg2, "on") != 0) || (str_eq(arg2, "off") != 0)))
    {
      app_telem_set_buffer(str_eq(arg2, "on") != 0);
      {
        app_telem_stats_t st;
        app_nvm_params_t params;

        app_telem_get_stats(&st);
        params.dest_ip = st.dest_ip;
        params.dest_port = st.dest_port;
        params.flags = telem_nvm_flags();
        int rc = app_nvm_save(&params);
        con_printf("telem buffer %s (nvm rc=%d)\r\n",
                   (st.buffer_enabled != 0U) ? "on" : "off", rc);
      }
    }
    else
    {
      con_printf("telem buffer %s\r\n",
                 (app_telem_buffer_enabled() != 0) ? "on" : "off");
    }
  }
  else if (str_eq(arg, "auto") != 0)
  {
    if ((arg2 != NULL) && ((str_eq(arg2, "on") != 0) || (str_eq(arg2, "off") != 0)))
    {
      int rc;

      app_telem_set_autostart(str_eq(arg2, "on") != 0);
      rc = telem_save_nvm();
      con_printf("telem auto %s (nvm rc=%d)\r\n",
                 (app_telem_autostart_enabled() != 0) ? "on" : "off", rc);
    }
    else
    {
      con_printf("telem auto %s\r\n",
                 (app_telem_autostart_enabled() != 0) ? "on" : "off");
    }
  }
  else
  {
    con_printf("telem: unknown subcommand '%s' (type 'help')\r\n", arg);
  }
}

static void do_wdg(const char *arg, const char *arg2, const char *arg3)
{
  if ((arg != NULL) && (str_eq(arg, "stall") != 0))
  {
    int want = 1;

    if (arg2 == NULL)
    {
      con_printf("usage: wdg stall <heartbeat> [0|1]\r\n");
      return;
    }
    if ((arg3 != NULL) && (str_eq(arg3, "0") != 0))
    {
      want = 0;
    }
    for (uint32_t i = 0U; i < (uint32_t)APP_HB_COUNT; i++)
    {
      if (str_eq(arg2, app_hb_name((app_hb_id_t)i)) != 0)
      {
        app_hb_set_stall((app_hb_id_t)i, want);
        con_printf("hb %s stall=%d (IWDG resets in ~%lums)\r\n",
                   arg2, want, (unsigned long)APP_WDG_TIMEOUT_MS +
                   APP_HB_STALL_MS);
        return;
      }
    }
    con_printf("no such heartbeat '%s'\r\n", arg2);
    return;
  }

  con_printf("iwdg timeout=%lums feed=%lums stall=%lums feeds=%lu\r\n",
             (unsigned long)APP_WDG_TIMEOUT_MS,
             (unsigned long)APP_WDG_FEED_MS,
             (unsigned long)APP_HB_STALL_MS,
             (unsigned long)app_watchdog_feed_count());
  for (uint32_t i = 0U; i < (uint32_t)APP_HB_COUNT; i++)
  {
    con_printf("  hb %-8s %lu%s\r\n", app_hb_name((app_hb_id_t)i),
               (unsigned long)app_hb_get((app_hb_id_t)i),
               (i == 0U) ? "  (this thread feeds the dog)" : "");
  }
}

static void print_tcp(void)
{
  app_tcpbench_stats_t st;
  app_net_status_t     nst;

  app_tcpbench_get_stats(&st);
  con_printf("tcp: listen=%s port=%lu conn=%lu sink_runs=%lu source_runs=%lu\r\n",
             (st.listening != 0U) ? "up" : "down",
             (unsigned long)st.port,
             (unsigned long)st.connections,
             (unsigned long)st.sink_runs,
             (unsigned long)st.source_runs);
  con_printf("tcp: last_bytes=%lu last_ms=%lu errors=%lu last_status=0x%lx\r\n",
             (unsigned long)st.last_bytes,
             (unsigned long)st.last_ms,
             (unsigned long)st.errors,
             (unsigned long)st.last_status);

  if (app_net_status_get(&nst) == 0)
  {
    con_printf("tcp: net tx=%lu/%lu B rx=%lu/%lu B conn=%lu retrans=%lu\r\n",
               (unsigned long)nst.tcp_packets_sent,
               (unsigned long)nst.tcp_bytes_sent,
               (unsigned long)nst.tcp_packets_received,
               (unsigned long)nst.tcp_bytes_received,
               (unsigned long)nst.tcp_connections,
               (unsigned long)nst.tcp_retransmits);
  }
}

static void fault_print_log(void)
{
  char buf[401];
  uint32_t size = 0U;
  uint32_t got = 0U;
  uint32_t off = 0U;

  if (app_fxsd_is_mounted() == 0U)
  {
    con_printf("fault log: card not mounted\r\n");
    return;
  }
  if (app_fxsd_file_size("FAULT.LOG", &size) != 0)
  {
    con_printf("fault log: FAULT.LOG missing\r\n");
    return;
  }
  off = (size > 380U) ? (size - 380U) : 0U;
  if (app_fxsd_read_at("FAULT.LOG", off, buf, sizeof(buf), &got) != 0)
  {
    con_printf("fault log: read failed\r\n");
    return;
  }

  char *p = buf;
  while ((p != NULL) && (*p != '\0'))
  {
    char *nl = strchr(p, '\n');
    if (nl != NULL)
    {
      *nl = '\0';
    }
    size_t len = strlen(p);
    while ((len > 0U) && (p[len - 1U] == '\r'))
    {
      p[--len] = '\0';
    }
    if (len > 0U)
    {
      con_printf("%s\r\n", p);
    }
    p = (nl != NULL) ? (nl + 1) : NULL;
  }
}

static void do_fault(const char *arg)
{
  if ((arg != NULL) && (str_eq(arg, "clear") != 0))
  {
    app_fault_clear();
    con_printf("fault: cleared\r\n");
  }
  else if ((arg != NULL) && (str_eq(arg, "log") != 0))
  {
    fault_print_log();
    return;
  }
  else if ((arg != NULL) && (str_eq(arg, "test") != 0))
  {
    /* Diagnostic: take a real UsageFault (escalated handler captures it into
       the backup domain) and let the unfed IWDG reset the board. */
    con_printf("fault: injecting usage fault; IWDG resets in ~%lums\r\n",
               (unsigned long)APP_WDG_TIMEOUT_MS);
    tx_thread_sleep(5);
    __asm volatile ("udf #0" ::: "memory");
    for (;;) {}
  }
  app_fault_report();
}

static void run_soak(const char *arg)
{
  uint32_t secs = 10U;
  uint32_t iters;
  int fail = 0;
  int started_acq = 0;
  int started_telem = 0;
  app_acq_stats_t    acq_before;
  app_acq_stats_t    acq_now;
  app_telem_stats_t  telem_before;
  app_telem_stats_t  telem_now;

  if ((arg != NULL) && (parse_u32(arg, &secs) != 0))
  {
    con_printf("usage: soak [seconds]\r\n");
    return;
  }
  if ((secs == 0U) || (secs > 3600U))
  {
    secs = 10U;
  }

  app_acq_get_stats(&acq_now);
  if (acq_now.running == 0U)
  {
    if (app_acq_start() != 0)
    {
      con_printf("soak: capture did not start\r\n");
      return;
    }
    started_acq = 1;
  }
  if (app_telem_running() == 0)
  {
    app_telem_start();
    started_telem = 1;
  }
  /* Let the socket/thread settle before taking the baseline. */
  for (uint32_t i = 0U; i < 5U; i++)
  {
    tx_thread_sleep(10);
    app_hb_mark(APP_HB_CONSOLE);
  }

  app_acq_get_stats(&acq_before);
  app_telem_get_stats(&telem_before);
  if (telem_before.socket_up == 0U)
  {
    con_printf("soak: telem socket not up (net init rc=0x%lx)\r\n",
               (unsigned long)net_dbg_init_rc);
    fail = 1;
  }
  con_printf("soak %lus starting windows=%lu telem_windows=%lu\r\n",
             (unsigned long)secs, (unsigned long)acq_before.windows,
             (unsigned long)telem_before.windows);

  iters = secs * (1000U / APP_MONITOR_PERIOD_MS);
  for (uint32_t i = 0U; (i < iters) && (fail == 0); i++)
  {
    tx_thread_sleep(APP_MS_TO_TICKS(APP_MONITOR_PERIOD_MS));
    app_hb_mark(APP_HB_CONSOLE);
    app_acq_get_stats(&acq_now);
    app_telem_get_stats(&telem_now);

    if (acq_now.windows < acq_before.windows)
    {
      con_printf("soak: window index went backwards\r\n");
      fail = 1;
    }
    else if ((acq_now.samples_dropped != acq_before.samples_dropped) ||
             (acq_now.windows_dropped != acq_before.windows_dropped))
    {
      con_printf("soak: acquisition dropped samples=%lu windows=%lu\r\n",
                 (unsigned long)(acq_now.samples_dropped - acq_before.samples_dropped),
                 (unsigned long)(acq_now.windows_dropped - acq_before.windows_dropped));
      fail = 1;
    }
    else if ((telem_now.errors != telem_before.errors) ||
             (telem_now.buffer_drops != telem_before.buffer_drops))
    {
      con_printf("soak: telem errors=%lu buffer_drops=%lu last=0x%lx\r\n",
                 (unsigned long)(telem_now.errors - telem_before.errors),
                 (unsigned long)(telem_now.buffer_drops - telem_before.buffer_drops),
                 (unsigned long)telem_now.last_status);
      fail = 1;
    }
    else if (telem_now.windows < telem_before.windows)
    {
      con_printf("soak: telem window counter went backwards\r\n");
      fail = 1;
    }
  }

  if (started_telem != 0)
  {
    app_telem_stop();
  }
  if (started_acq != 0)
  {
    app_acq_stop();
  }
  app_acq_get_stats(&acq_now);
  app_telem_get_stats(&telem_now);

  {
    uint32_t win = acq_now.windows - acq_before.windows;
    uint32_t elapsed_ms = secs * 1000U;
    uint32_t rate_x10 = (elapsed_ms != 0U) ? ((win * 10000U) / elapsed_ms) : 0U;
    uint32_t twin = telem_now.windows - telem_before.windows;

    if (win == 0U)
    {
      con_printf("soak: no windows produced\r\n");
      fail = 1;
    }
    con_printf("soak %s windows=%lu (%lu.%lu win/s) telem_windows=%lu "
               "samples=%lu drops=%lu windows_dropped=%lu telem_errors=%lu "
               "buffer_drops=%lu\r\n",
               (fail != 0) ? "FAIL" : "PASS",
               (unsigned long)win, (unsigned long)(rate_x10 / 10U),
               (unsigned long)(rate_x10 % 10U),
               (unsigned long)twin,
               (unsigned long)(acq_now.samples - acq_before.samples),
               (unsigned long)(acq_now.samples_dropped - acq_before.samples_dropped),
               (unsigned long)(acq_now.windows_dropped - acq_before.windows_dropped),
               (unsigned long)(telem_now.errors - telem_before.errors),
               (unsigned long)(telem_now.buffer_drops - telem_before.buffer_drops));
  }
  app_stacks_report();
}

static void print_help(void)
{
  /* one line per call: con_printf() truncates at CON_LINE_MAX */
  con_printf("help                 this text\r\n");
  con_printf("net [status]         IP/link/packet/pool/ARP/ICMP/stack snapshot\r\n");
  con_printf("net link             PHY registers, speed and link transition counters\r\n");
  con_printf("net ping A.B.C.D     ICMP echo from the board\r\n");
  con_printf("net log on|off       periodic 1 s status line\r\n");
  con_printf("net phy down|up      PHY power-down diagnostic (offline buffer test)\r\n");
  con_printf("acq [status]         4-channel 10 kHz capture counters\r\n");
  con_printf("acq start|stop       start/stop capture (A0..A3, 500-frame windows)\r\n");
  con_printf("telem [status]       UDP window stream state\r\n");
  con_printf("telem start|stop     start/stop streaming to the PC\r\n");
  con_printf("telem dest A.B.C.D [port]  set destination and save it to Flash NVM\r\n");
  con_printf("telem buffer on|off  offline SD buffering (saved in NVM)\r\n");
  con_printf("rtc [set YYYY-MM-DD HH:MM:SS]  RTC calendar used for TEL1 epoch\r\n");
  con_printf("sd [status|mount|format [sectors]]  SPI microSD card / FileX\r\n");
  con_printf("fs                   FileX volume status and free space\r\n");
  con_printf("ls                   list files on the mounted card\r\n");
  con_printf("sf [status|clear]    store-and-forward buffer state\r\n");
  con_printf("nvm [status|reset]   Flash parameter NVM state / erase\r\n");
  con_printf("swap [status|on|off] dual-bank SWAP_BANK state / boot the other bank\r\n");
  con_printf("telem auto on|off    start acq+telem after boot (saved in NVM)\r\n");
  con_printf("tcp [status]         TCP throughput endpoint (port 5006) state\r\n");
  con_printf("wdg [stall <hb> 0|1] IWDG timeout/heartbeats; simulate a stalled thread\r\n");
  con_printf("fault [clear|log|test] reset cause / fault record / FAULT.LOG tail / inject fault\r\n");
  con_printf("ver                  firmware name, git hash, build date, -O level\r\n");
  con_printf("soak [seconds]       local capture+telem self-check (default 10 s)\r\n");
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
  else if ((str_eq(cmd, "ver") != 0) || (str_eq(cmd, "version") != 0))
  {
    app_info_report();
  }
  else if (str_eq(cmd, "fault") != 0)
  {
    do_fault(arg);
  }
  else if (str_eq(cmd, "wdg") != 0)
  {
    do_wdg(arg, arg2, arg3);
  }
  else if (str_eq(cmd, "tcp") != 0)
  {
    print_tcp();
  }
  else if (str_eq(cmd, "soak") != 0)
  {
    run_soak(arg);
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
  else if (str_eq(cmd, "rtc") != 0)
  {
    do_rtc(arg, arg2, arg3);
  }
  else if (str_eq(cmd, "sd") != 0)
  {
    do_sd(arg, arg2);
  }
  else if (str_eq(cmd, "fs") != 0)
  {
    app_fxsd_report();
  }
  else if (str_eq(cmd, "ls") != 0)
  {
    int count = app_fxsd_list();
    if (count < 0)
    {
      con_printf("ls: card not mounted\r\n");
    }
    else
    {
      con_printf("ls: %d file(s)\r\n", count);
    }
  }
  else if (str_eq(cmd, "sf") != 0)
  {
    do_sf(arg);
  }
  else if (str_eq(cmd, "nvm") != 0)
  {
    do_nvm(arg);
  }
  else if (str_eq(cmd, "swap") != 0)
  {
    do_swap(arg);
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
    else if (str_eq(arg, "phy") != 0)
    {
      if ((arg2 != NULL) &&
          ((str_eq(arg2, "down") != 0) || (str_eq(arg2, "up") != 0)))
      {
        int rc = app_eth_phy_power(str_eq(arg2, "down") != 0);
        con_printf("net phy %s rc=%d\r\n", arg2, rc);
      }
      else
      {
        con_printf("usage: net phy down|up\r\n");
      }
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
    app_hb_mark(APP_HB_CONSOLE);
    if (app_console_get_line(line, sizeof(line)) != 0)
    {
      console_dispatch(line);
      con_printf("> ");
    }
    tx_thread_sleep(1);           /* 10 ms */
  }
}
