/**
  ******************************************************************************
  * @file    Core/Src/main.c
  * @brief   NUCLEO-H753ZI data logger, stage 3: acquisition -> CSV on FileX.
  *
  *   Threads
  *     sampler  (prio 5)  drains the DMA ring, builds 500-frame window records
  *     writer   (prio 6)  formats the CSV lines and appends them to the open
  *                        FileX file, rotating at APP_ACQ_FILE_MAX_BYTES
  *     console  (prio 8)  line-oriented command interpreter on USART3
  *     usb_rx   (prio 9)  USBX device stack (CDC-ACM + MSC) + host -> console
  *     usb_tx   (prio 10) queued console output -> host
  *     monitor  (prio 20) heartbeat
  *
  *   Storage is the LevelX NOR simulator in RAM (app_fxdisk.c, carried over
  *   unchanged from the H563ZI project), so the whole pipeline can be proven
  *   before a real SD card is wired in at stage 4.
  ******************************************************************************
  */

#include "app_acq.h"
#include "app_config.h"
#include "app_fxdisk.h"
#include "app_autolog.h"
#include "app_log.h"
#include "app_sdspi.h"
#include "app_usb.h"
#include "app_media.h"
#include "app_msc.h"
#include "app_fxsd.h"
#include "app_rtc.h"
#include "app_stacks.h"
#include "app_watchdog.h"
#include "main.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CON_STACK_SIZE      4096U
#define SAMPLER_STACK_SIZE  2048U
#define WRITER_STACK_SIZE   4096U
/* The monitor runs app_media_service(), which can mount FileX when the host
   unplugs. That is filesystem work on this stack: at 1024 bytes the high-water
   mark reached 944, i.e. 80 bytes of headroom, so give it room. */
#define MONITOR_STACK_SIZE  3072U

static TX_THREAD con_thread, sampler_thread, writer_thread, monitor_thread;
static TX_THREAD usb_rx_thread, usb_tx_thread;
static uint8_t con_stack[CON_STACK_SIZE];
static uint8_t sampler_stack[SAMPLER_STACK_SIZE];
static uint8_t writer_stack[WRITER_STACK_SIZE];
static uint8_t monitor_stack[MONITOR_STACK_SIZE];
static uint8_t usb_rx_stack[APP_STACK_USB_RX];
static uint8_t usb_tx_stack[APP_STACK_USB_TX];

static void con_entry(ULONG input);
static void monitor_entry(ULONG input);
static void console_dispatch(char *line);
static void run_soak(const char *arg);
static int cat_chunk(const char *data, uint32_t len, void *ctx);
static void SystemClock_Config(void);
static void MX_GPIO_Init(void);

volatile uint32_t tx_dbg_cmds = 0;
volatile uint32_t tx_dbg_uptime_ticks = 0;

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();
  app_log_init();
  app_acq_system_init();

  /* LSE preferred, LSI fallback; a warm reset keeps the running calendar. */
  {
    int rtc_rc = app_rtc_init();
    char stamp[24];
    app_rtc_format(stamp, sizeof(stamp));
    app_log_printf("rtc rc=%d ready=%d now=%s\r\n", rtc_rc,
                   app_rtc_ready(), stamp);
  }

  tx_kernel_enter();
  for (;;) {}
}

void tx_application_define(void *first_unused_memory)
{
  (void)first_unused_memory;

  app_log_thread_init();
  app_log_set_ready();


  app_fxdisk_system_init();
  app_fxsd_system_init();
  app_acq_thread_init();
  app_sdspi_lock_init();
  app_media_system_init();
  app_usb_system_init();

  app_stacks_bind(APP_STK_SAMPLER, sampler_stack, SAMPLER_STACK_SIZE);
  app_stacks_bind(APP_STK_WRITER, writer_stack, WRITER_STACK_SIZE);
  app_stacks_bind(APP_STK_CONSOLE, con_stack, CON_STACK_SIZE);
  app_stacks_bind(APP_STK_MONITOR, monitor_stack, MONITOR_STACK_SIZE);
  app_stacks_bind(APP_STK_USB_RX, usb_rx_stack, APP_STACK_USB_RX);
  app_stacks_bind(APP_STK_USB_TX, usb_tx_stack, APP_STACK_USB_TX);

  if (tx_thread_create(&sampler_thread, "sampler", app_acq_sampler_entry, 0,
                       sampler_stack, SAMPLER_STACK_SIZE,
                       5, 5, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
  if (tx_thread_create(&writer_thread, "writer", app_acq_writer_entry, 0,
                       writer_stack, WRITER_STACK_SIZE,
                       6, 6, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
  if (tx_thread_create(&con_thread, "console", con_entry, 0,
                       con_stack, CON_STACK_SIZE,
                       8, 8, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
  if (tx_thread_create(&usb_rx_thread, "usb_rx", app_usb_rx_thread_entry, 0,
                       usb_rx_stack, APP_STACK_USB_RX,
                       APP_PRIO_USB_RX, APP_PRIO_USB_RX,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
  if (tx_thread_create(&usb_tx_thread, "usb_tx", app_usb_tx_thread_entry, 0,
                       usb_tx_stack, APP_STACK_USB_TX,
                       APP_PRIO_USB_TX, APP_PRIO_USB_TX,
                       TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
  if (tx_thread_create(&monitor_thread, "monitor", monitor_entry, 0,
                       monitor_stack, MONITOR_STACK_SIZE,
                       20, 20, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
}

/* ---- console ------------------------------------------------------------- */

static void con_entry(ULONG input)
{
  char line[160];

  (void)input;

  app_log_printf("\r\nH753ZI auto logger (Tx-Acq-AutoLog)\r\n");
  app_log_printf("SYSCLK=%lu Hz  tick=%lu Hz\r\n",
                 (unsigned long)SystemCoreClock,
                 (unsigned long)TX_TIMER_TICKS_PER_SECOND);

  app_fxdisk_init();
  if (app_fxdisk_mount() != 0)
  {
    app_log_printf("mount failed, formatting\r\n");
    (void)app_fxdisk_format();
    (void)app_fxdisk_mount();
  }
  /* Prefer the card when one is present and mountable: it survives a reset,
     the RAM disk does not. Falling back keeps the logger usable with no card. */
  if (app_acq_set_target(1) == 0)
  {
    app_log_printf("logging to SD card\r\n");
    app_fxsd_report();
  }
  else
  {
    (void)app_acq_set_target(0);
    app_log_printf("logging to RAM disk (no usable card)\r\n");
  }

  app_rtc_report();
  /* Why the previous reset happened; RSR is sticky until written back. */
  {
    uint32_t rsr = RCC->RSR;

    app_log_printf("reset rsr=0x%08lx iwdg=%lu pin=%lu por=%lu sft=%lu\r\n",
                   (unsigned long)rsr,
                   (unsigned long)((rsr & RCC_RSR_IWDG1RSTF) ? 1U : 0U),
                   (unsigned long)((rsr & RCC_RSR_PINRSTF) ? 1U : 0U),
                   (unsigned long)((rsr & RCC_RSR_PORRSTF) ? 1U : 0U),
                   (unsigned long)((rsr & RCC_RSR_SFTRSTF) ? 1U : 0U));
  }

  app_log_printf("AUTOLOG ready: press USER (B1) to start a %lu s capture to SD\r\n",
                 (unsigned long)(APP_AUTOLOG_DURATION_MS / 1000UL));
  app_autolog_set_ready();
  app_log_printf("type 'help' for commands\r\n> ");

  char usb_line[160];
  uint32_t usb_len = 0U;

  for (;;)
  {
    if (app_log_get_line(line, sizeof(line)) != 0)
    {
      console_dispatch(line);
      app_log_printf("> ");
    }

    /* Both channels are served from this thread, so a command typed on the
       USB port and one typed on USART3 are still handled one at a time. */
    uint8_t chunk[64];
    uint32_t got;

    while ((got = app_usb_read(chunk, sizeof(chunk))) > 0U)
    {
      for (uint32_t i = 0U; i < got; i++)
      {
        char c = (char)chunk[i];

        if ((c == '\r') || (c == '\n'))
        {
          if (usb_len > 0U)
          {
            usb_line[usb_len] = '\0';
            usb_len = 0U;
            console_dispatch(usb_line);
            app_log_printf("> ");
          }
        }
        else if ((c == 0x08) || (c == 0x7F))
        {
          if (usb_len > 0U)
          {
            usb_len--;
          }
        }
        else if (usb_len < (sizeof(usb_line) - 1U))
        {
          usb_line[usb_len++] = c;
        }
      }
    }

    app_hb_mark(APP_HB_CONSOLE);
    tx_thread_sleep(1);
  }
}

/** Streams a file to the console through app_fxdisk_read_stream(). */
static int cat_chunk(const char *data, uint32_t len, void *ctx)
{
  (void)ctx;
  app_log_write(data, len);
  return 0;
}

static int str_eq(const char *a, const char *b)
{
  return strcmp(a, b) == 0;
}

/* Commands that touch the volume or the card directly. While the host owns the
   card, FileX is unmounted and even a block-level read would race the host's own
   FAT updates, so these all have to stand aside. */
static int touches_card(const char *cmd)
{
  static const char *const blocked[] = {
      "ls", "cat", "fs", "medium", "sd", "sdread", "sdwrite", "sdcs",
      "sdburst", "sdprobe", "sdbench", "sdsoak"};

  for (uint32_t i = 0U; i < (sizeof(blocked) / sizeof(blocked[0])); i++)
  {
    if (str_eq(cmd, blocked[i]) != 0)
    {
      return 1;
    }
  }
  return 0;
}

static void console_dispatch(char *line)
{
  char *cmd = strtok(line, " \t");
  char *arg = strtok(NULL, " \t");

  tx_dbg_cmds++;

  if (cmd == NULL)
  {
    return;
  }

  if ((app_media_owner_is_host() != 0) && (touches_card(cmd) != 0))
  {
    app_log_printf("'%s' unavailable: the card is handed to the host (media fw)\r\n", cmd);
    return;
  }

  if (str_eq(cmd, "help"))
  {
    app_log_printf("help                this text\r\n"
                   "fs                  disk status\r\n"
                   "ls                  list files\r\n"
                   "cat <name>          dump a file\r\n"
                   "acq start|stop      control capture\r\n"
                   "acq                 statistics\r\n"
                   "dac <0..4095>       drive PA4 (DAC1_OUT1)\r\n"
                   "adc                 read PA4 back on ADC2/INP18\r\n"
                   "level               polled code on A0/A1/A2/A3 and PA4\r\n"
                   "sd                  init/probe the SPI microSD card\r\n"
                   "sdread <lba>        read one 512-byte block\r\n"
                   "sdwrite <lba>       write a pattern and verify it\r\n"
                   "sdcs 0|1            drive CS low/high (meter check)\r\n"
                   "sdburst [n]         clock n bytes with CS low\r\n"
                   "sdprobe             dump the raw CMD0 byte exchange\r\n"
                   "rtc [set <when>]    calendar, e.g. rtc set 2026-01-25 10:30:00\r\n"
                   "wdg [stall <hb>]    watchdog + heartbeat counters\r\n"
                   "stacks              thread stack high-water marks\r\n"
                   "soak [seconds]      timed capture self-check (default 10)\r\n"
                   "autolog [start|stop|press]  USER-button auto logger state / control\r\n"
                   "usb                 CDC-ACM counters\r\n"
                   "usbregs             USBX/PCD state and OTG_FS registers\r\n"
                   "usbtest             toggle the D+ pull-up, log the pad level\r\n"
                   "usbrecon            drop the pull-up 200 ms (host re-enumerates)\r\n"
                   "house               on-board VDDA / die temperature / VBAT (ADC3)\r\n"
                   "media [host|fw]     card ownership: hand it to the host or take it back\r\n"
                   "msc                 mass-storage LUN counters\r\n"
                   "sdbench             CMD17 vs CMD18 read throughput\r\n"
                   "sdsoak [MB]         sustained read, catches the card lock-up\r\n"
                   "medium [0|1]        log to RAM disk (0) or SD card (1)\r\n");
  }
  else if (str_eq(cmd, "fs"))
  {
    app_fxdisk_report();
  }
  else if (str_eq(cmd, "ls"))
  {
    if (strcmp(app_acq_target_name(), "sd") == 0)
    {
      (void)app_fxsd_list();
    }
    else
    {
      (void)app_fxdisk_list();
    }
  }
  else if (str_eq(cmd, "cat"))
  {
    uint32_t total = 0U;

    if (arg == NULL)
    {
      app_log_printf("usage: cat <name>\r\n");
      return;
    }
    int rc;
    int sd = (strcmp(app_acq_target_name(), "sd") == 0);

    if (sd)
    {
      if (app_fxsd_lock() == 0)
      {
        rc = app_fxsd_read_stream(arg, cat_chunk, NULL, &total);
        (void)app_fxsd_unlock();
      }
      else
      {
        rc = -1;
      }
    }
    else
    {
      if (app_fxdisk_lock() == 0)
      {
        rc = app_fxdisk_read_stream(arg, cat_chunk, NULL, &total);
        (void)app_fxdisk_unlock();
      }
      else
      {
        rc = -1;
      }
    }
    app_log_printf("\r\n-- %lu bytes in %s (rc=%d)\r\n",
                   (unsigned long)total, arg, rc);
  }
  else if (str_eq(cmd, "acq"))
  {
    if ((arg != NULL) && str_eq(arg, "start"))
    {
      int rc = app_acq_start();
      app_log_printf("acq start rc=%d\r\n", rc);
    }
    else if ((arg != NULL) && str_eq(arg, "stop"))
    {
      app_acq_stop();
      app_log_printf("acq stopped\r\n");
      app_acq_report();
    }
    else
    {
      app_acq_report();
    }
  }
  else if (str_eq(cmd, "medium"))
  {
    if (arg == NULL)
    {
      app_log_printf("medium=%s (0=ram 1=sd)\r\n", app_acq_target_name());
      return;
    }
    int t = (int)strtoul(arg, NULL, 0);
    int rc = app_acq_set_target(t);
    app_log_printf("medium %d rc=%d -> %s\r\n", t, rc, app_acq_target_name());
    if (t == 1)
    {
      app_fxsd_report();
    }
  }
  else if (str_eq(cmd, "sd"))
  {
    int rc = app_sdspi_init();
    app_log_printf("sd init rc=%d step=%lu ready=%d blocks=%lu addrd=%lu\r\n",
                   rc, (unsigned long)app_sdspi_init_step(),
                   app_sdspi_ready(), (unsigned long)app_sdspi_blocks(),
                   (unsigned long)app_sdspi_block_addressed());
    app_sdspi_info();
    app_sdspi_pins();
    app_sdspi_miso();
  }
  else if (str_eq(cmd, "sdread"))
  {
    uint32_t lba = (arg != NULL) ? (uint32_t)strtoul(arg, NULL, 0) : 0U;
    static uint8_t blk[APP_SD_BLOCK_SIZE];
    int rc = app_sdspi_read_block(lba, blk);
    app_log_printf("sdread lba=%lu rc=%d\r\n", (unsigned long)lba, rc);
    if (rc == 0)
    {
      app_log_printf("  %02x %02x %02x %02x %02x %02x %02x %02x ... %02x %02x\r\n",
                     blk[0], blk[1], blk[2], blk[3], blk[4], blk[5], blk[6],
                     blk[7], blk[510], blk[511]);
    }
  }
  else if (str_eq(cmd, "sdwrite"))
  {
    uint32_t lba = (arg != NULL) ? (uint32_t)strtoul(arg, NULL, 0) : 0U;
    static uint8_t tx[APP_SD_BLOCK_SIZE];
    static uint8_t rx[APP_SD_BLOCK_SIZE];
    int rc;

    for (uint32_t i = 0; i < APP_SD_BLOCK_SIZE; i++)
    {
      tx[i] = (uint8_t)(i ^ lba);
    }
    rc = app_sdspi_write_block(lba, tx);
    app_log_printf("sdwrite lba=%lu rc=%d\r\n", (unsigned long)lba, rc);
    if (rc != 0)
    {
      return;
    }
    rc = app_sdspi_read_block(lba, rx);
    if (rc != 0)
    {
      app_log_printf("  readback rc=%d\r\n", rc);
      return;
    }
    app_log_printf("  readback %s\r\n",
                   (memcmp(tx, rx, APP_SD_BLOCK_SIZE) == 0) ? "MATCH" : "MISMATCH");
  }
  else if (str_eq(cmd, "sdprobe"))
  {
    (void)app_sdspi_init();
    app_sdspi_probe();
    app_sdspi_echo();
    app_log_printf("step=%lu ready=%d\r\n",
                   (unsigned long)app_sdspi_init_step(), app_sdspi_ready());
  }
  else if (str_eq(cmd, "sdcs"))
  {
    uint32_t lvl = (arg != NULL) ? (uint32_t)strtoul(arg, NULL, 0) : 0U;
    app_sdspi_set_cs(lvl);
    app_sdspi_pins();
    app_sdspi_miso();
  }
  else if (str_eq(cmd, "sdburst"))
  {
    uint32_t n = (arg != NULL) ? (uint32_t)strtoul(arg, NULL, 0) : 16U;
    app_sdspi_clock_burst(n);
    app_sdspi_pins();
    app_sdspi_miso();
    app_log_printf("burst %lu bytes with CS low\r\n", (unsigned long)n);
  }
  else if (str_eq(cmd, "qinfo"))
  {
    app_acq_queue_report();
  }
  else if (str_eq(cmd, "level"))
  {
    /* The three-point check: wire PA4 (DAC1_OUT1) to A1 (PC0) and the DAC code
       must appear 16x larger on PC0. Comparing codes avoids any VDDA error,
       because the DAC and the ADC use the same reference. */
    static const uint32_t chans[5] = {ADC_CHANNEL_15, ADC_CHANNEL_10,
                                      ADC_CHANNEL_13, ADC_CHANNEL_5,
                                      ADC_CHANNEL_18};
    static const char *const names[5] = {"A0 PA3/INP15", "A1 PC0/INP10",
                                         "A2 PC3/INP13", "A3 PB1/INP5 ",
                                         "PA4 INP18    "};

    for (uint32_t i = 0U; i < 5U; i++)
    {
      uint32_t avg = 0U;
      int rc = app_acq_level_read(chans[i], &avg);

      if (rc == 0)
      {
        /* Integer millivolts: newlib-nano has no %f without -u _printf_float,
           and a silent empty field is worse than no field at all. */
        uint32_t mv = (avg * 3300U) / 65535U;

        app_log_printf("  %s code=%5lu  %lu.%03lu V\r\n", names[i],
                       (unsigned long)avg,
                       (unsigned long)(mv / 1000U),
                       (unsigned long)(mv % 1000U));
      }
      else
      {
        app_log_printf("  %s rc=%d\r\n", names[i], rc);
      }
    }
  }
  else if (str_eq(cmd, "dac"))
  {
    unsigned long code = 0UL;
    if (arg == NULL)
    {
      app_log_printf("usage: dac <0..4095>\r\n");
      return;
    }
    code = strtoul(arg, NULL, 0);
    app_log_printf("dac %lu rc=%d\r\n", code, app_acq_dac_set((uint32_t)code));
  }
  else if (str_eq(cmd, "adc"))
  {
    uint32_t raw = 0U;
    int rc = app_acq_loopback_read(&raw);
    app_log_printf("PA4/INP18 raw=%lu rc=%d\r\n", (unsigned long)raw, rc);
  }
  else if (str_eq(cmd, "rtc"))
  {
    if (arg == NULL)
    {
      app_rtc_report();
    }
    else if (str_eq(arg, "set"))
    {
      char when[32];
      char *date = strtok(NULL, " \t");
      char *clock = strtok(NULL, " \t");
      int rc;

      if (date == NULL)
      {
        app_log_printf("usage: rtc set YYYY-MM-DD HH:MM:SS\r\n");
        return;
      }
      snprintf(when, sizeof(when), "%s %s", date,
               (clock != NULL) ? clock : "00:00:00");
      rc = app_rtc_set_from_string(when);
      if (rc == 0)
      {
        char now[24];
        app_rtc_format(now, sizeof(now));
        app_log_printf("rtc set to %s\r\n", now);
      }
      else
      {
        app_log_printf("rtc set rc=%d (want YYYY-MM-DD HH:MM:SS)\r\n", rc);
      }
    }
    else
    {
      app_log_printf("usage: rtc | rtc set YYYY-MM-DD HH:MM:SS\r\n");
    }
  }
  else if (str_eq(cmd, "wdg"))
  {
    if ((arg != NULL) && str_eq(arg, "stall"))
    {
      char *name = strtok(NULL, " \t");
      char *on = strtok(NULL, " \t");
      uint32_t i;

      if (name == NULL)
      {
        app_log_printf("usage: wdg stall <heartbeat> [0|1]\r\n");
        return;
      }
      for (i = 1U; i < (uint32_t)APP_HB_COUNT; i++)
      {
        if (strcmp(name, app_hb_name((app_hb_id_t)i)) == 0)
        {
          int want = (on == NULL) ? 1 : atoi(on);
          app_hb_set_stall((app_hb_id_t)i, want);
          app_log_printf("hb %s stall=%d (IWDG resets in ~%lums)\r\n",
                         name, want, (unsigned long)APP_WDG_TIMEOUT_MS +
                         APP_HB_STALL_MS);
          return;
        }
      }
      app_log_printf("no such heartbeat '%s'\r\n", name);
      return;
    }

    app_log_printf("iwdg timeout=%lums feed=%lums feeds=%lu\r\n",
                   (unsigned long)APP_WDG_TIMEOUT_MS,
                   (unsigned long)APP_WDG_FEED_MS,
                   (unsigned long)app_watchdog_feed_count());
    for (uint32_t i = 0U; i < (uint32_t)APP_HB_COUNT; i++)
    {
      app_log_printf("  hb %-8s %lu%s\r\n", app_hb_name((app_hb_id_t)i),
                     (unsigned long)app_hb_get((app_hb_id_t)i),
                     (i == 0U) ? "  (this thread feeds the dog)" : "");
    }
  }
  else if (str_eq(cmd, "usb"))
  {
    app_usb_report();
  }
  else if (str_eq(cmd, "usbregs"))
  {
    app_usb_report_regs();
  }
  else if (str_eq(cmd, "usbtest"))
  {
    app_usb_pullup_test();
  }
  else if (str_eq(cmd, "usbrecon"))
  {
    app_usb_reconnect();
  }
  else if (str_eq(cmd, "sdbench"))
  {
    app_sdspi_bench();
  }
  else if (str_eq(cmd, "sdsoak"))
  {
    app_sdspi_soak((arg != NULL) ? (uint32_t)strtoul(arg, NULL, 10) : 4U);
  }
  else if (str_eq(cmd, "house"))
  {
    app_acq_house_t h;

    if (app_acq_house_read(&h) == 0)
    {
      app_log_printf("house vdda=%lu mV  temp=%d C  vbat=%lu mV\r\n",
                     (unsigned long)h.vdda_mv, h.temp_c,
                     (unsigned long)h.vbat_mv);
      app_log_printf("house raw vrefint=%lu ts=%lu vbat=%lu (ADC3, no external parts)\r\n",
                     (unsigned long)h.vrefint_raw, (unsigned long)h.ts_raw,
                     (unsigned long)h.vbat_raw);
    }
    else
    {
      app_log_printf("house: ADC3 read failed\r\n");
    }
  }
  else if (str_eq(cmd, "media"))
  {
    if (arg == NULL)
    {
      app_media_report();
    }
    else if (str_eq(arg, "host"))
    {
      int rc = app_media_handover();

      app_log_printf("media host rc=%d (0=host owns the card)\r\n", rc);
    }
    else if (str_eq(arg, "fw"))
    {
      char *flag = strtok(NULL, " \t");
      int rc = app_media_reclaim((flag != NULL) && str_eq(flag, "force"));

      app_log_printf("media fw rc=%d (0=firmware owns the card)\r\n", rc);
    }
    else
    {
      app_log_printf("usage: media | media host | media fw [force]\r\n");
    }
  }
  else if (str_eq(cmd, "msc"))
  {
    app_msc_report();
  }
  else if (str_eq(cmd, "stacks"))
  {
    app_stacks_report();
  }
  else if (str_eq(cmd, "autolog"))
  {
    if ((arg != NULL) && str_eq(arg, "start"))
    {
      int rc = app_autolog_start();
      app_log_printf("autolog start rc=%d\r\n", rc);
    }
    else if ((arg != NULL) && str_eq(arg, "stop"))
    {
      app_autolog_stop();
      app_log_printf("autolog stop\r\n");
    }
    else if ((arg != NULL) && str_eq(arg, "press"))
    {
      app_autolog_sim_press();
      app_log_printf("autolog press queued\r\n");
    }
    else
    {
      app_autolog_report();
    }
  }
  else if (str_eq(cmd, "soak"))
  {
    run_soak(arg);
  }
  else
  {
    app_log_printf("unknown command '%s' (try help)\r\n", cmd);
  }
}

/* ---- soak self-check ----------------------------------------------------- */

/* Runs the full pipeline for a while and asserts the invariants that matter:
   records keep coming, nothing is dropped, the medium stays healthy and the
   timestamps move forward. */
static void run_soak(const char *arg)
{
  app_acq_stats_t before;
  app_acq_stats_t now;
  uint32_t secs = (arg != NULL) ? (uint32_t)strtoul(arg, NULL, 10) : 10U;
  uint32_t last_windows;
  uint32_t elapsed_ticks = 0U;
  uint32_t iters;
  int fail = 0;

  if ((secs == 0U) || (secs > 3600U))
  {
    secs = 10U;
  }

  if (app_acq_start() != 0)
  {
    app_log_printf("soak: capture did not start\r\n");
    return;
  }
  /* Baseline after start(): app_acq_start() zeroes the counters by design, so
     sampling them first made a second soak report a huge negative delta. */
  app_acq_get_stats(&before);
  last_windows = before.windows;

  char stamp[24];
  app_rtc_format(stamp, sizeof(stamp));
  app_log_printf("soak %lus on %s starting %s\r\n", (unsigned long)secs,
                 app_acq_target_name(), stamp);

  iters = secs * (1000U / APP_MONITOR_PERIOD_MS);
  for (uint32_t i = 0U; i < iters; i++)
  {
    tx_thread_sleep(APP_MS_TO_TICKS(APP_MONITOR_PERIOD_MS));
    elapsed_ticks += APP_MS_TO_TICKS(APP_MONITOR_PERIOD_MS);
    /* A long command keeps this thread alive; only a real hang stops the
       marks. Without this, soak tripped the watchdog on the console. */
    app_hb_mark(APP_HB_CONSOLE);
    app_acq_get_stats(&now);

    if (now.windows < last_windows)
    {
      app_log_printf("soak: window index went backwards\r\n");
      fail = 1;
      break;
    }
    if ((now.drops != before.drops) || (now.media_errors != before.media_errors))
    {
      app_log_printf("soak: health broke at %lums drops=%lu media_err=%lu\r\n",
                     (unsigned long)((i + 1U) * APP_MONITOR_PERIOD_MS),
                     (unsigned long)now.drops,
                     (unsigned long)now.media_errors);
      fail = 1;
      break;
    }
    last_windows = now.windows;
  }

  app_acq_stop();
  app_acq_get_stats(&now);

  uint32_t win = now.windows - before.windows;
  uint32_t elapsed_ms = elapsed_ticks * (1000U / APP_TICK_HZ);
  if (win == 0U)
  {
    app_log_printf("soak: no windows produced\r\n");
    fail = 1;
  }

  uint32_t rate_x10 = (elapsed_ms != 0U) ? ((win * 10000U) / elapsed_ms) : 0U;
  app_log_printf("soak %s windows=%lu samples=%lu drops=%lu media_err=%lu "
                 "files=%lu %lu.%lu win/s\r\n",
                 (fail != 0) ? "FAIL" : "PASS",
                 (unsigned long)win,
                 (unsigned long)(now.samples - before.samples),
                 (unsigned long)(now.drops - before.drops),
                 (unsigned long)(now.media_errors - before.media_errors),
                 (unsigned long)(now.files - before.files),
                 (unsigned long)(rate_x10 / 10U),
                 (unsigned long)(rate_x10 % 10U));
  app_stacks_report();
}

/* ---- monitor ------------------------------------------------------------- */

static void monitor_entry(ULONG input)
{
  (void)input;

  int wdg_up = 0;

  for (;;)
  {
    tx_dbg_uptime_ticks = tx_time_get();
    app_hb_mark(APP_HB_MONITOR);

    if (wdg_up == 0)
    {
      /* Started here rather than in main(): the 4 s window must not open
         before the filesystems and the threads are alive. */
      app_watchdog_init();
      wdg_up = 1;
      app_log_printf("iwdg armed (timeout=%lums)\r\n",
                     (unsigned long)APP_WDG_TIMEOUT_MS);
    }

    (void)app_watchdog_poll();
    app_media_service();
    app_autolog_poll();

    tx_thread_sleep(APP_MS_TO_TICKS(APP_MONITOR_PERIOD_MS));
  }
}

/* ---- hardware ------------------------------------------------------------ */

static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef gpio = {0};

  LED1_GPIO_CLK_ENABLE();
  gpio.Mode  = GPIO_MODE_OUTPUT_PP;
  gpio.Pull  = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_LOW;
  gpio.Pin   = LED1_PIN | APP_LED_RED_Pin;   /* LD3 red = watchdog fault */
  HAL_GPIO_Init(LED1_GPIO_PORT, &gpio);
  HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN | APP_LED_RED_Pin, GPIO_PIN_RESET);

  /* USER button B1: active high, internal pull-down, polled by the monitor. */
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Pull = GPIO_PULLDOWN;
  gpio.Pin  = USER_BTN1_PIN;
  HAL_GPIO_Init(USER_BTN1_GPIO_PORT, &gpio);
  gpio.Pin  = USER_BTN2_PIN;
  HAL_GPIO_Init(USER_BTN2_GPIO_PORT, &gpio);
}

static void SystemClock_Config(void)
{
  RCC_OscInitTypeDef osc = {0};
  RCC_ClkInitTypeDef clk = {0};
  RCC_PeriphCLKInitTypeDef pclk = {0};
  uint32_t t0;

  if (HAL_PWREx_ConfigSupply(PWR_LDO_SUPPLY) != HAL_OK) { Error_Handler(); }

  t0 = HAL_GetTick();
  while (!__HAL_PWR_GET_FLAG(PWR_FLAG_ACTVOSRDY))
  {
    if ((HAL_GetTick() - t0) > 100U) { Error_Handler(); }
  }

  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);
  t0 = HAL_GetTick();
  while (!__HAL_PWR_GET_FLAG(PWR_FLAG_VOSRDY))
  {
    if ((HAL_GetTick() - t0) > 100U) { Error_Handler(); }
  }

  osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  osc.HSEState       = RCC_HSE_BYPASS;
  osc.HSIState       = RCC_HSI_OFF;
  osc.CSIState       = RCC_CSI_OFF;
  osc.PLL.PLLState   = RCC_PLL_ON;
  osc.PLL.PLLSource  = RCC_PLLSOURCE_HSE;
  osc.PLL.PLLM       = 4;
  osc.PLL.PLLN       = 400;
  osc.PLL.PLLP       = 2;
  osc.PLL.PLLQ       = 4;
  osc.PLL.PLLR       = 2;
  osc.PLL.PLLRGE     = RCC_PLL1VCIRANGE_1;
  osc.PLL.PLLVCOSEL  = RCC_PLL1VCOWIDE;
  if (HAL_RCC_OscConfig(&osc) != HAL_OK) { Error_Handler(); }

  clk.ClockType      = RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_HCLK |
                       RCC_CLOCKTYPE_D1PCLK1 | RCC_CLOCKTYPE_PCLK1 |
                       RCC_CLOCKTYPE_PCLK2 | RCC_CLOCKTYPE_D3PCLK1;
  clk.SYSCLKSource   = RCC_SYSCLKSOURCE_PLLCLK;
  clk.SYSCLKDivider  = RCC_SYSCLK_DIV1;
  clk.AHBCLKDivider  = RCC_HCLK_DIV2;
  clk.APB3CLKDivider = RCC_APB3_DIV2;
  clk.APB1CLKDivider = RCC_APB1_DIV2;
  clk.APB2CLKDivider = RCC_APB2_DIV2;
  clk.APB4CLKDivider = RCC_APB4_DIV2;
  if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK) { Error_Handler(); }

  /* 36 MHz ADC kernel clock on PLL2P (M=4, N=180, P=10). */
  pclk.PeriphClockSelection = RCC_PERIPHCLK_ADC;
  pclk.AdcClockSelection    = RCC_ADCCLKSOURCE_PLL2;
  pclk.PLL2.PLL2M           = 4;
  pclk.PLL2.PLL2N           = 180;
  pclk.PLL2.PLL2P           = 10;
  pclk.PLL2.PLL2Q           = 4;
  pclk.PLL2.PLL2R           = 2;
  pclk.PLL2.PLL2RGE         = RCC_PLL2VCIRANGE_1;
  pclk.PLL2.PLL2VCOSEL      = RCC_PLL2VCOWIDE;
  if (HAL_RCCEx_PeriphCLKConfig(&pclk) != HAL_OK) { Error_Handler(); }

  __HAL_RCC_CSI_ENABLE();
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  HAL_EnableCompensationCell();
}

void Error_Handler(void)
{
  __disable_irq();
  for (;;) {}
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  if (htim->Instance == TIM2)
  {
    HAL_IncTick();
  }
  else if (htim->Instance == TIM3)
  {
    app_acq_tim_event();
  }
}
