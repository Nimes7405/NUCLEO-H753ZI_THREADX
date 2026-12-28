#ifndef APP_CONFIG_H
#define APP_CONFIG_H

#include "main.h"
#include "tx_api.h"

/* ThreadX tick is 100 Hz (see tx_user.h). */
#define APP_TICK_HZ             100U
#define APP_MS_TO_TICKS(ms)     (((ms) * APP_TICK_HZ) / 1000U)

/* Heartbeat ids. Index 0 is the monitor itself and is deliberately skipped by
   app_watchdog_poll(): the thread that feeds the dog cannot also be the one
   being watched by it. */
typedef enum
{
  APP_HB_MONITOR = 0,
  APP_HB_CONSOLE,
  APP_HB_SAMPLER,
  APP_HB_WRITER,
  APP_HB_USB_RX,
  APP_HB_USB_TX,
  APP_HB_COUNT
} app_hb_id_t;

/* A thread that has not marked its heartbeat for this long is treated as
   stalled; the IWDG is then left unfed and resets the board. */
/* How often the monitor thread supervises heartbeats and the canary guard. */
#define APP_MONITOR_PERIOD_MS   100U
#define APP_HB_STALL_MS         1500U
#define APP_WDG_TIMEOUT_MS      4000U
#define APP_WDG_FEED_MS         500U

/* Automatic logger session triggered by the USER button. */
#define APP_AUTOLOG_DURATION_MS    (60UL * 60UL * 1000UL)   /* 1 hour */
#define APP_AUTOLOG_DEBOUNCE_MS    50U
#define APP_AUTOLOG_LED_IDLE_MS    500U   /* LD1 half-period: 1 Hz slow blink */
#define APP_AUTOLOG_LED_RUN_MS     100U   /* LD1 half-period: 5 Hz fast blink */

/* LD3 (red) on NUCLEO-H753ZI; latched on when the IWDG is deliberately no
   longer fed, so a fault-reset is visibly different from a power cycle. */
#define APP_LED_RED_GPIO_Port   GPIOB
#define APP_LED_RED_Pin         GPIO_PIN_14

/* USBX: the CDC rings are separate from the log ring so a stalled host can
   never apply back-pressure to the acquisition path. */
#define APP_USB_RX_SIZE         1024U
#define APP_USB_TX_SIZE         4096U
#define APP_USB_POOL_SIZE       40960U  /* 5 endpoints x 4 KB + control */
#define APP_USB_STRING_MAX      192U
/* Bounded transfers, in ThreadX ticks: the read must stay well under
   APP_HB_STALL_MS or an idle link would look like a stalled thread. */
#define APP_USB_READ_TIMEOUT    10U
#define APP_USB_WRITE_TIMEOUT   20U

#define APP_PRIO_USB_RX         9U
#define APP_PRIO_USB_TX         10U
#define APP_STACK_USB_RX        2048U
#define APP_STACK_USB_TX        1536U

#endif
