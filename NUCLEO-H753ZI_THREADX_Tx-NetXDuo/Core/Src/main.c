/**
  ******************************************************************************
  * @file    Core/Src/main.c
  * @brief   NUCLEO-H753ZI Ethernet + NetXDuo (stage 12 of the port).
  *
  *   The board's RMII PHY (LAN8742A) and the NetXDuo 6.1 stack from the
  *   STM32Cube H5 package, on a static 192.168.1.220/24:
  *
  *     - main() brings the MAC up before the scheduler: the MDIO scan needs
  *       HAL_Delay(), and the ST driver wants an initialised handle;
  *     - MPU_Config() keeps the DMA-visible .bss non-cacheable and turns the
  *       I/D-caches on (see the comment there);
  *     - app_net.c creates the pool/IP instance/ARP/ICMP/UDP and a UDP echo
  *       on port 7, and issues NX_LINK_ENABLE once the PHY reports a link;
  *     - a monitor thread prints one status line per second, and a HardFault
  *       prints PC/LR/CFSR over the console (SWD halt is unreliable here).
  *
  *   Observables are also exported as `tx_dbg_*` / `net_dbg_*` variables.
  ******************************************************************************
  */

#include "app_eth.h"
#include "app_net.h"
#include "main.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

/* ---- console ------------------------------------------------------------- */

static UART_HandleTypeDef huart3;
static TX_MUTEX           console_mutex;

#define CON_LINE_MAX 160U

void con_raw(const char *s)
{
  (void)HAL_UART_Transmit(&huart3, (uint8_t *)s, (uint16_t)strlen(s), 100U);
}

void con_raw_printf(const char *fmt, ...)
{
  char line[CON_LINE_MAX];
  va_list args;
  int len;

  va_start(args, fmt);
  len = vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);

  if (len > 0)
  {
    if ((unsigned)len >= sizeof(line))
    {
      len = (int)sizeof(line) - 1;
    }
    (void)HAL_UART_Transmit(&huart3, (uint8_t *)line, (uint16_t)len, 100U);
  }
}

void con_printf(const char *fmt, ...)
{
  char line[CON_LINE_MAX];
  va_list args;
  int len;

  if (tx_mutex_get(&console_mutex, TX_WAIT_FOREVER) != TX_SUCCESS)
  {
    return;
  }

  va_start(args, fmt);
  len = vsnprintf(line, sizeof(line), fmt, args);
  va_end(args);

  if (len > 0)
  {
    if ((unsigned)len >= sizeof(line))
    {
      len = (int)sizeof(line) - 1;
    }
    (void)HAL_UART_Transmit(&huart3, (uint8_t *)line, (uint16_t)len, 100U);
  }

  (void)tx_mutex_put(&console_mutex);
}

/* ---- threads ------------------------------------------------------------- */

#define LED_STACK_SIZE      1024U
#define WORKER_STACK_SIZE   1024U
#define MONITOR_STACK_SIZE  2048U

static TX_THREAD led_thread;
static TX_THREAD worker_thread;
static TX_THREAD monitor_thread;

static uint8_t led_stack[LED_STACK_SIZE];
static uint8_t worker_stack[WORKER_STACK_SIZE];
static uint8_t monitor_stack[MONITOR_STACK_SIZE];

static void led_thread_entry(ULONG arg);
static void worker_thread_entry(ULONG arg);
static void monitor_thread_entry(ULONG arg);

/* ---- OpenOCD-observable state -------------------------------------------- */

volatile uint32_t tx_dbg_led_toggles  = 0;
volatile uint32_t tx_dbg_worker_loops = 0;
volatile uint32_t tx_dbg_monitor_prints = 0;
volatile uint32_t tx_dbg_uptime_ticks = 0;
volatile uint32_t tx_dbg_console_errors = 0;
volatile uint32_t tx_dbg_tick_count  = 0;
volatile uint32_t tx_dbg_tick_cycles = 0;   /* DWT cycles per TIM6 period */


/* ---- start-up ------------------------------------------------------------ */

static void SystemClock_Config(void);
static void MPU_Config(void);
static void MX_GPIO_Init(void);
static void MX_USART3_Init(void);

static int eth_init_rc;

int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MPU_Config();
  MX_GPIO_Init();
  MX_USART3_Init();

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

  if (tx_mutex_create(&console_mutex, "console", TX_INHERIT) != TX_SUCCESS)
  {
    Error_Handler();
  }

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

  app_net_thread_create();
}

static void led_thread_entry(ULONG arg)
{
  (void)arg;
  for (;;)
  {
    HAL_GPIO_TogglePin(LED1_GPIO_PORT, LED1_PIN);
    tx_dbg_led_toggles++;
    tx_thread_sleep(50);          /* 500 ms at 100 Hz */
  }
}

static void worker_thread_entry(ULONG arg)
{
  (void)arg;
  for (;;)
  {
    tx_dbg_worker_loops++;
    tx_thread_sleep(1);           /* 10 ms */
  }
}

static void monitor_thread_entry(ULONG arg)
{
  (void)arg;

  con_printf("\r\nH753ZI Ethernet bring-up (ThreadX + NetXDuo)\r\n");
  con_printf("tick = %lu Hz, SYSCLK = %lu Hz\r\n",
             (unsigned long)TX_TIMER_TICKS_PER_SECOND,
             (unsigned long)SystemCoreClock);

  con_printf("eth init rc=%d (%s)\r\n", eth_init_rc,
             (eth_init_rc == 0) ? "MAC up, PHY found" :
             (eth_init_rc == -1) ? "HAL_ETH_Init failed" : "no PHY on MDIO");
  app_eth_report();

  for (;;)
  {
    tx_dbg_uptime_ticks = tx_time_get();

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
    tx_thread_sleep(100);         /* 1 s */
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
  gpio.Pin   = LED1_PIN;
  HAL_GPIO_Init(LED1_GPIO_PORT, &gpio);
  HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN, GPIO_PIN_RESET);
}

static void MX_USART3_Init(void)
{
  huart3.Instance          = CONSOLE_UART;
  huart3.Init.BaudRate     = CONSOLE_BAUD;
  huart3.Init.WordLength   = UART_WORDLENGTH_8B;
  huart3.Init.StopBits     = UART_STOPBITS_1;
  huart3.Init.Parity       = UART_PARITY_NONE;
  huart3.Init.Mode         = UART_MODE_TX_RX;
  huart3.Init.HwFlowCtl    = UART_HWCONTROL_NONE;
  huart3.Init.OverSampling = UART_OVERSAMPLING_16;
  huart3.Init.OneBitSampling = UART_ONE_BIT_SAMPLE_DISABLE;
  huart3.Init.ClockPrescaler = UART_PRESCALER_DIV1;
  huart3.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;

  if (HAL_UART_Init(&huart3) != HAL_OK)
  {
    Error_Handler();
  }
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
}

void Error_Handler(void)
{
  __disable_irq();
  for (;;) {}
}
