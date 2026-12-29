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
  APP_HB_TELEM,
  APP_HB_STORAGE,
  APP_HB_NET,
  APP_HB_ECHO,
  APP_HB_TCP,
  APP_HB_WORKER,
  APP_HB_LED,
  APP_HB_COUNT
} app_hb_id_t;

/* A thread that has not marked its heartbeat for this long is treated as
   stalled; the IWDG is then left unfed and resets the board. */
#define APP_MONITOR_PERIOD_MS   100U
#define APP_HB_STALL_MS         1500U
#define APP_WDG_TIMEOUT_MS      4000U
#define APP_WDG_FEED_MS         500U

/* LD3 (red) on NUCLEO-H753ZI; latched on when the IWDG is deliberately no
   longer fed, so a fault reset is visibly different from a power cycle. */
#define APP_LED_RED_GPIO_Port   GPIOB
#define APP_LED_RED_Pin         GPIO_PIN_14

/* ---- telemetry stream ---------------------------------------------------- */
/* Where the acquisition windows are sent. The development PC is 192.168.1.3
   and the board 192.168.1.220 (app_net.h). Overridable at runtime with
   `telem dest A.B.C.D [port]`, which also saves the pair to Flash NVM. */
#define APP_TELEM_DEST_IP       0xC0A80103UL   /* 192.168.1.3  */
#define APP_TELEM_DEST_PORT     5005U
#define APP_TELEM_LOCAL_PORT    5005U

/* Frames per UDP datagram. 170 frames x 4 ch x 2 B = 1360 B of samples; with
   the 32 B header and the 4 B CRC the datagram is 1396 B, under the 1472 B
   IP payload limit, so no window needs IP fragmentation. 500 frames split
   into 170 + 170 + 160. */
#define APP_TELEM_CHUNK_FRAMES  170U

/* Windows in flight between the sampler and the sender: 16 x 50 ms = 0.8 s
   of slack. Power of two (masked indices). */
#define APP_ACQ_WINDOW_QUEUE    16U

#endif
