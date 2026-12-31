/**
  ******************************************************************************
  * @file    Core/Src/main.c
  * @brief   NUCLEO-H753ZI telemetry reliability node (route 1 P4).
  *
  *   Built on the Tx-NetTools bring-up (RMII + LAN8742A + NetXDuo 6.1, static
  *   192.168.1.220/24, `net` console), plus the acquisition chain from
  *   Tx-Acq-FileLog:
  *
  *     - main() sets up PLL2 for the 36 MHz ADC kernel clock, configures
  *       ADC1/TIM3/DMA1 and brings the MAC up, all before the scheduler;
  *     - MPU_Config() keeps the DMA-visible .bss (NetXDuo descriptors and
  *       packet pool, and now the ADC DMA buffer too) non-cacheable and turns
  *       the I/D-caches on - the window ring lives in D2 SRAM instead;
  *     - app_acq.c builds 500-frame raw windows from the 10 kHz chain and
  *       publishes them on a zero-copy ring; app_telem.c splits each window
  *       into three TEL1 datagrams with a CRC32 and sends them with UDP;
  *     - app_net.c owns the IP instance, the port 7 echo, the link watch and
  *       `net status`; app_cmd.c is the console (`net`, `acq`, `telem`, ...);
  *     - a monitor thread prints one status line per second (`net log off`
  *       silences it), and a HardFault prints PC/LR/CFSR over the console.
  *
  *   Observables are also exported as `tx_dbg_*` / `net_dbg_*` variables.
  ******************************************************************************
  */

#include "app_acq.h"
#include "app_cmd.h"
#include "app_config.h"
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

/* ---- threads ------------------------------------------------------------- */

#define LED_STACK_SIZE      1024U
#define WORKER_STACK_SIZE   1024U
#define MONITOR_STACK_SIZE  2048U
#define SAMPLER_STACK_SIZE  2048U
#define STORAGE_STACK_SIZE  4096U

static TX_THREAD led_thread;
static TX_THREAD worker_thread;
static TX_THREAD monitor_thread;
static TX_THREAD sampler_thread;
static TX_THREAD storage_thread;

static uint8_t led_stack[LED_STACK_SIZE];
static uint8_t worker_stack[WORKER_STACK_SIZE];
static uint8_t monitor_stack[MONITOR_STACK_SIZE];
static uint8_t sampler_stack[SAMPLER_STACK_SIZE];
static uint8_t storage_stack[STORAGE_STACK_SIZE];

static void led_thread_entry(ULONG arg);
static void worker_thread_entry(ULONG arg);
static void monitor_thread_entry(ULONG arg);
static void storage_thread_entry(ULONG arg);
static int rtc_init_rc;

/* ---- OpenOCD-observable state -------------------------------------------- */

volatile uint32_t tx_dbg_led_toggles  = 0;
volatile uint32_t tx_dbg_worker_loops = 0;
volatile uint32_t tx_dbg_monitor_prints = 0;
volatile uint32_t tx_dbg_uptime_ticks = 0;
volatile uint32_t tx_dbg_console_errors = 0;
volatile uint32_t tx_dbg_tick_count  = 0;
volatile uint32_t tx_dbg_tick_cycles = 0;   /* DWT cycles per TIM6 period */

/* 1 while the monitor thread prints its 1 s status line (`net log`). */
volatile uint32_t monitor_log_on = 1U;


/* ---- start-up ------------------------------------------------------------ */

static void SystemClock_Config(void);
static void MPU_Config(void);
static void MX_GPIO_Init(void);

static int eth_init_rc;

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MPU_Config();
  MX_GPIO_Init();
  app_console_init();

  /* Capture the reset cause and the backup-domain fault record before the
     RTC or any later init can touch the backup registers. */
  app_fault_init();

  /* Parameter NVM lives in Flash bank 2 sectors 6/7; reading it needs no
     ThreadX objects, so load the defaults before the kernel starts. */
  app_nvm_init();

  /* ADC1/TIM3/DMA1 for the 10 kHz capture chain; peripherals only. */
  app_acq_system_init();

  /* LSE preferred, LSI fallback; a warm reset keeps the running calendar. */
  rtc_init_rc = app_rtc_init();

  /* The MAC/DMA has to be ready before NetXDuo's driver is handed the handle,
     and its PHY scan needs HAL_Delay() - so it runs here, with interrupts on,
     before the scheduler takes over. */
  eth_init_rc = app_eth_init();

  /* Never returns: tx_application_define() takes over from here. */
  tx_kernel_enter();

  for (;;) {}
}

/**
  * @brief AXI SRAM, first 128 KB: Normal memory, non-cacheable. Then turn the
  *        D-cache on for everything else.
  *
  *   Two reasons for the region:
  *     - the Ethernet DMA descriptors and the NetXDuo packet pool both live in
  *       .bss, which sits in the first 128 KB of AXI SRAM (the linker script
  *       asserts that it stays there), and the DMA must see every CPU write
  *       without any cache maintenance;
  *     - the ST MAC driver does SCB_InvalidateDCache_by_Addr() on the receive
  *       buffers, and that operation is only defined with the D-cache enabled -
  *       with CCR.DC = 0 it raises an imprecise bus fault on this core.
  *
  *   Every packet buffer the driver hands to the DMA therefore ends up
  *   non-cacheable and the driver's invalidate/clean calls become no-ops.
  */
static void MPU_Config(void)
{
  MPU_Region_InitTypeDef region = {0};

  HAL_MPU_Disable();

  region.Enable           = MPU_REGION_ENABLE;
  region.Number           = MPU_REGION_NUMBER0;
  region.BaseAddress      = 0x24000000U;
  region.Size             = MPU_REGION_SIZE_128KB;
  region.SubRegionDisable = 0x00U;
  region.TypeExtField     = MPU_TEX_LEVEL1;          /* Normal, non-cacheable */
  region.AccessPermission = MPU_REGION_FULL_ACCESS;
  region.DisableExec      = MPU_INSTRUCTION_ACCESS_ENABLE;
  region.IsShareable      = MPU_ACCESS_NOT_SHAREABLE;
  region.IsCacheable      = MPU_ACCESS_NOT_CACHEABLE;
  region.IsBufferable     = MPU_ACCESS_NOT_BUFFERABLE;
  HAL_MPU_ConfigRegion(&region);

  HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);

  SCB_EnableICache();
  SCB_EnableDCache();
}

/**
  * @brief ThreadX callback that creates the initial application threads.
  *        Runs with interrupts disabled, before the scheduler starts.
  */
void tx_application_define(void *first_unused_memory)
{
  (void)first_unused_memory;

  app_console_thread_init();
  app_fxsd_system_init();
  app_sdspi_lock_init();
  app_sfbuf_thread_init();
  app_eth_thread_init();

  app_stacks_bind(APP_STK_MONITOR, monitor_stack, MONITOR_STACK_SIZE);
  app_stacks_bind(APP_STK_LED, led_stack, LED_STACK_SIZE);
  app_stacks_bind(APP_STK_WORKER, worker_stack, WORKER_STACK_SIZE);
  app_stacks_bind(APP_STK_SAMPLER, sampler_stack, SAMPLER_STACK_SIZE);
  app_stacks_bind(APP_STK_STORAGE, storage_stack, STORAGE_STACK_SIZE);

  if (tx_thread_create(&led_thread, "led", led_thread_entry, 0,
                       led_stack, LED_STACK_SIZE,
                       10, 10, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }

  if (tx_thread_create(&worker_thread, "worker", worker_thread_entry, 0,
                       worker_stack, WORKER_STACK_SIZE,
                       12, 12, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }

  if (tx_thread_create(&monitor_thread, "monitor", monitor_thread_entry, 0,
                       monitor_stack, MONITOR_STACK_SIZE,
                       20, 20, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }

  app_cmd_thread_init();
  app_acq_thread_init();
  if (tx_thread_create(&sampler_thread, "sampler", app_acq_sampler_entry, 0,
                       sampler_stack, SAMPLER_STACK_SIZE,
                       5, 5, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
  app_net_thread_create();
  app_telem_thread_init();
  app_tcpbench_thread_init();
  if (tx_thread_create(&storage_thread, "storage", storage_thread_entry, 0,
                       storage_stack, STORAGE_STACK_SIZE,
                       25, 25, TX_NO_TIME_SLICE, TX_AUTO_START) != TX_SUCCESS)
  {
    Error_Handler();
  }
}

/* Mounts the microSD card and scans for store-and-forward files.  Runs after
   the scheduler starts because FileX and the card init use ThreadX services
   and HAL_Delay(); retries every 30 s while no card is present. */
static void storage_thread_entry(ULONG arg)
{
  uint32_t tries = 0U;

  (void)arg;

  for (;;)
  {
    app_hb_mark(APP_HB_STORAGE);
    if (app_fxsd_is_mounted() != 0)
    {
      break;
    }
    int rc = app_fxsd_mount();
    if (rc == 0)
    {
      con_printf("sd: mounted\r\n");
      app_fxsd_report();
      app_sfbuf_on_mount();
      (void)app_fault_log_to_sd();
      break;
    }
    if ((tries == 0U) || ((tries % 10U) == 0U))
    {
      con_printf("sd: not mounted yet (rc=%d)\r\n", rc);
    }
    tries++;
    /* 30 s wait in 100 ms slices so the heartbeat keeps moving. */
    for (uint32_t i = 0U; i < 300U; i++)
    {
      tx_thread_sleep(1);
      app_hb_mark(APP_HB_STORAGE);
    }
  }

  for (;;)
  {
    tx_thread_sleep(10);
    app_hb_mark(APP_HB_STORAGE);
  }
}

static void led_thread_entry(ULONG arg)
{
  (void)arg;
  for (;;)
  {
    HAL_GPIO_TogglePin(LED1_GPIO_PORT, LED1_PIN);
    tx_dbg_led_toggles++;
    app_hb_mark(APP_HB_LED);
    tx_thread_sleep(50);          /* 500 ms at 100 Hz */
  }
}

static void worker_thread_entry(ULONG arg)
{
  (void)arg;
  for (;;)
  {
    tx_dbg_worker_loops++;
    app_hb_mark(APP_HB_WORKER);
    tx_thread_sleep(1);           /* 10 ms */
  }
}

static void monitor_thread_entry(ULONG arg)
{
  uint32_t wdg_up = 0U;
  uint32_t autostart_done = 0U;
  uint32_t autostart_next_probe = 0U;
  uint32_t last_log_tick = 0U;

  (void)arg;

  con_printf("\r\nH753ZI Ethernet bring-up (ThreadX + NetXDuo)\r\n");
  con_printf("tick = %lu Hz, SYSCLK = %lu Hz\r\n",
             (unsigned long)TX_TIMER_TICKS_PER_SECOND,
             (unsigned long)SystemCoreClock);
  app_info_report();
  app_fault_report();

  con_printf("eth init rc=%d (%s)\r\n", eth_init_rc,
             (eth_init_rc == 0) ? "MAC up, PHY found" :
             (eth_init_rc == -1) ? "HAL_ETH_Init failed" : "no PHY on MDIO");
  app_eth_report();
  con_printf("rtc init rc=%d\r\n", rtc_init_rc);
  app_rtc_report();
  app_nvm_report();

  for (;;)
  {
    tx_dbg_uptime_ticks = tx_time_get();
    app_hb_mark(APP_HB_MONITOR);

    if (wdg_up == 0U)
    {
      /* Armed here rather than in main(): the 4 s window must not open before
         the filesystems and all supervised threads are alive. */
      app_watchdog_init();
      wdg_up = 1U;
      con_printf("iwdg armed (timeout=%lums, feed=%lums, stall=%lums)\r\n",
                 (unsigned long)APP_WDG_TIMEOUT_MS,
                 (unsigned long)APP_WDG_FEED_MS,
                 (unsigned long)APP_HB_STALL_MS);
    }

    (void)app_watchdog_poll();

    /* P4 autostart: after link-up, verify the ARP/PC path with a bounded ping
       before starting the stream, so a reset/power cycle never spends the
       first seconds sending into an unresolved ARP queue (which drops the
       packets while send() still returns success).  The flag is in NVM. */
    if ((autostart_done == 0U) && (app_telem_autostart_enabled() != 0) &&
        (app_net_link_up() != 0) && (app_eth_link_up() != 0) &&
        ((int32_t)(tx_dbg_uptime_ticks - autostart_next_probe) >= 0))
    {
      app_telem_stats_t st;
      uint32_t rtt_us = 0U;
      uint32_t nx_status = 0U;

      app_telem_get_stats(&st);
      if (app_net_ping(st.dest_ip, 200U, &rtt_us, &nx_status) == 0)
      {
        autostart_done = 1U;
        int rc = app_acq_start();
        app_telem_start();
        con_printf("autostart: path ready (ping %lu us), acq rc=%d, telem on\r\n",
                   (unsigned long)rtt_us, rc);
      }
      else
      {
        autostart_next_probe = tx_time_get() + TX_TIMER_TICKS_PER_SECOND;
        con_printf("autostart: waiting for %lu.%lu.%lu.%lu (ping rc=0x%lx)\r\n",
                   (unsigned long)((st.dest_ip >> 24) & 0xFFU),
                   (unsigned long)((st.dest_ip >> 16) & 0xFFU),
                   (unsigned long)((st.dest_ip >> 8) & 0xFFU),
                   (unsigned long)(st.dest_ip & 0xFFU),
                   (unsigned long)nx_status);
      }
    }

    if (monitor_log_on == 0U)
    {
      /* silent: `net log on` brings the line back */
    }
    else if ((tx_dbg_uptime_ticks - last_log_tick) >= 10U)
    {
      last_log_tick = tx_dbg_uptime_ticks;

      if (net_dbg_init_rc != 0U)
      {
        con_printf("[%6lu ms] net=fail at step %lu rc=0x%lx\r\n",
                   (unsigned long)((tx_dbg_uptime_ticks * 1000UL) / TX_TIMER_TICKS_PER_SECOND),
                   (unsigned long)net_dbg_init_step,
                   (unsigned long)net_dbg_init_rc);
      }
      else
      {
        uint32_t tx = 0U;
        uint32_t rx = 0U;

        app_net_packet_counts(&tx, &rx);

        con_printf("[%6lu ms] net=%s link=%s ip=%lu.%lu.%lu.%lu tx=%lu rx=%lu echo=%lu/%lu irq=%lu worker=%lu led=%lu\r\n",
                   (unsigned long)((tx_dbg_uptime_ticks * 1000UL) / TX_TIMER_TICKS_PER_SECOND),
                   app_net_link_up() ? "up" : "wait",
                   app_eth_link_up() ? "up" : "down",
                   (unsigned long)((app_net_ip_address() >> 24) & 0xFFU),
                   (unsigned long)((app_net_ip_address() >> 16) & 0xFFU),
                   (unsigned long)((app_net_ip_address() >> 8) & 0xFFU),
                   (unsigned long)(app_net_ip_address() & 0xFFU),
                   (unsigned long)tx,
                   (unsigned long)rx,
                   (unsigned long)net_dbg_echo_rx,
                   (unsigned long)net_dbg_echo_tx,
                   (unsigned long)eth_irq_count,
                   (unsigned long)tx_dbg_worker_loops,
                   (unsigned long)tx_dbg_led_toggles);
      }
      tx_dbg_monitor_prints++;
    }

    tx_thread_sleep(10);          /* 100 ms watchdog poll period */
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
}

/**
  * @brief  400 MHz CPU, 200 MHz AXI, 100 MHz APB. Same tree as the LED and
  *         acquisition probes, minus the ADC-specific PLL2 setup.
  */
static void SystemClock_Config(void)
{
  RCC_OscInitTypeDef osc = {0};
  RCC_ClkInitTypeDef clk = {0};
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

  /* 36 MHz ADC kernel clock on PLL2P (M=4, N=180, P=10), same as the
     acquisition probe and Tx-Acq-FileLog. Do not call
     HAL_RCCEx_PeriphCLKConfig() for anything else without filling PLL2 in:
     it reprograms every PLL the struct mentions, zeros included. */
  {
    RCC_PeriphCLKInitTypeDef pclk = {0};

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
  }

  __HAL_RCC_CSI_ENABLE();
  __HAL_RCC_SYSCFG_CLK_ENABLE();
  HAL_EnableCompensationCell();
}

/**
  * @brief TIM6 update callback - the HAL time base.
  *
  *   HAL_TIM_IRQHandler() dispatches here; without this HAL_GetTick() would
  *   stay at 0 and every HAL_Delay()/timeout in the HAL would misbehave, so
  *   the HAL tick has to be advanced explicitly from the timer callback.
  */
void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)
{
  static uint32_t last_cycle;

  if (htim->Instance == TIM2)
  {
    uint32_t now_cycle = DWT->CYCCNT;
    if (last_cycle != 0U)
    {
      tx_dbg_tick_cycles = now_cycle - last_cycle;
    }
    last_cycle = now_cycle;
    tx_dbg_tick_count++;
    HAL_IncTick();
  }
  else if (htim->Instance == TIM3)
  {
    app_acq_tim_event();
  }
}

void Error_Handler(void)
{
  __disable_irq();
  for (;;) {}
}
