/**
  ******************************************************************************
  * @file    Core/Src/app_console.c
  * @brief   Console: USART3 output (mutex-protected) and interrupt-driven input.
  *
  *   ThreadX threads share one UART, so every write takes a mutex; the line
  *   reader is fed by the RX interrupt and only ever touched by the console
  *   thread.
  ******************************************************************************
  */

#include "app_console.h"
#include "main.h"

#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#define CON_LINE_MAX     200U
#define CON_RX_RING      256U

UART_HandleTypeDef huart3;   /* not static: USART3_IRQHandler() needs it */
static TX_MUTEX console_mutex;
static volatile uint32_t console_ready;

/* Single byte re-armed by the RX interrupt; the ISR moves it into the ring. */
static uint8_t rx_byte;
static volatile uint8_t rx_ring[CON_RX_RING];
static volatile uint32_t rx_head;
static volatile uint32_t rx_tail;

volatile uint32_t console_rx_dropped;

static void console_uart_init(void);

void app_console_init(void)
{
  console_uart_init();
  (void)HAL_UART_Receive_IT(&huart3, &rx_byte, 1U);
}

/**
  * @brief ThreadX objects for the console. Must run from
  *        tx_application_define(): creating a mutex before tx_kernel_enter()
  *        happens on an uninitialised kernel and corrupts its bookkeeping.
  */
void app_console_thread_init(void)
{
  if (tx_mutex_create(&console_mutex, "console", TX_INHERIT) != TX_SUCCESS)
  {
    Error_Handler();
  }
  console_ready = 1U;
}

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

  if (console_ready == 0U)
  {
    /* Before tx_application_define() the mutex does not exist yet (e.g. an
       RTC prescaler repair message during app_rtc_init() in main()). */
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
    return;
  }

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

void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)
{
  if (huart->Instance != USART3)
  {
    return;
  }

  uint32_t next = (rx_head + 1U) & (CON_RX_RING - 1U);
  if (next != rx_tail)
  {
    rx_ring[rx_head] = rx_byte;
    rx_head = next;
  }
  else
  {
    console_rx_dropped++;
  }
  (void)HAL_UART_Receive_IT(&huart3, &rx_byte, 1U);
}

/**
  * @brief UART error recovery.
  *
  *   On an overrun or framing error HAL_UART_IRQHandler() ends the reception
  *   and leaves it stopped; without re-arming here one glitch on PD9 silently
  *   kills the console for the rest of the boot while the transmitter keeps
  *   working, so the symptom is "no commands are ever accepted".
  */
void HAL_UART_ErrorCallback(UART_HandleTypeDef *huart)
{
  if (huart->Instance != USART3)
  {
    return;
  }

  __HAL_UART_CLEAR_PEFLAG(huart);
  __HAL_UART_CLEAR_FEFLAG(huart);
  __HAL_UART_CLEAR_NEFLAG(huart);
  __HAL_UART_CLEAR_OREFLAG(huart);
  huart->ErrorCode = HAL_UART_ERROR_NONE;

  (void)HAL_UART_Receive_IT(&huart3, &rx_byte, 1U);
}

int app_console_get_line(char *out, uint32_t max)
{
  static char line[CON_LINE_MAX];
  static uint32_t len;

  while (rx_tail != rx_head)
  {
    char c = (char)rx_ring[rx_tail];
    rx_tail = (rx_tail + 1U) & (CON_RX_RING - 1U);

    if ((c == '\r') || (c == '\n'))
    {
      if (len == 0U)
      {
        continue;
      }
      line[len] = '\0';
      len = 0U;
      strncpy(out, line, max - 1U);
      out[max - 1U] = '\0';
      return 1;
    }

    if ((c == 0x08) || (c == 0x7F))
    {
      if (len > 0U) { len--; }
      continue;
    }

    if (len < (CON_LINE_MAX - 1U))
    {
      line[len++] = c;
    }
  }
  return 0;
}

/**
  * @brief USART3 on PD8/PD9 (ST-LINK VCP, UM2407 Table 10).
  */
static void console_uart_init(void)
{
  huart3.Instance                    = CONSOLE_UART;
  huart3.Init.BaudRate               = CONSOLE_BAUD;
  huart3.Init.WordLength             = UART_WORDLENGTH_8B;
  huart3.Init.StopBits               = UART_STOPBITS_1;
  huart3.Init.Parity                 = UART_PARITY_NONE;
  huart3.Init.Mode                   = UART_MODE_TX_RX;
  huart3.Init.HwFlowCtl              = UART_HWCONTROL_NONE;
  huart3.Init.OverSampling           = UART_OVERSAMPLING_16;
  huart3.Init.OneBitSampling         = UART_ONE_BIT_SAMPLE_DISABLE;
  huart3.Init.ClockPrescaler         = UART_PRESCALER_DIV1;
  huart3.AdvancedInit.AdvFeatureInit = UART_ADVFEATURE_NO_INIT;

  if (HAL_UART_Init(&huart3) != HAL_OK)
  {
    Error_Handler();
  }

  /* Priority 6: never the lowest level - ThreadX keeps level 15 for PendSV. */
  HAL_NVIC_SetPriority(USART3_IRQn, 6U, 0U);
  HAL_NVIC_EnableIRQ(USART3_IRQn);
}
