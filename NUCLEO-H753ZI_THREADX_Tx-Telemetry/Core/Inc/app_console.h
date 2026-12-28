#ifndef APP_CONSOLE_H
#define APP_CONSOLE_H

#include <stdint.h>

/*
 * USART3 console (ST-LINK VCP, PD8/PD9): output is mutex-protected so every
 * ThreadX thread can print, and the interrupt-driven input feeds a line
 * reader that the console thread drains.
 */

/* UART + NVIC + RX interrupt; call from main() before the kernel starts. */
void app_console_init(void);

/* Creates the output mutex; call from tx_application_define(). */
void app_console_thread_init(void);

void con_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Polled UART write with no locking: usable before the kernel starts and from
   fault handlers. */
void con_raw(const char *s);
void con_raw_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* 1 when a complete line is available; console thread only. */
int app_console_get_line(char *out, uint32_t max);

/* Input bytes dropped because the ring was full (typed faster than drained). */
extern volatile uint32_t console_rx_dropped;

#endif
