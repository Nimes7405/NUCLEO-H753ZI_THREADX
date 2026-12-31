#ifndef APP_ACQ_H
#define APP_ACQ_H

#include <stdint.h>
#include "tx_api.h"

#define APP_ACQ_CH_MAX          4U
#define APP_ACQ_WINDOW_FRAMES   500U
#define APP_ACQ_RATE_HZ         10000U

/*
 * TIM3 TRGO -> ADC1 (4 ranks) -> DMA1 stream 1 circular.
 *
 * The sampler thread turns the sample stream into fixed 500-frame windows
 * (50 ms at 10 kHz, 4 channels, 16-bit) and publishes them on a single
 * producer / single consumer ring in D2 SRAM. The telemetry sender reads a
 * window in place - no copy between the two - and releases it when sent.
 */

typedef struct
{
  uint32_t index;        /* window number since acq start */
  uint32_t t_ms;         /* uptime ms when the window closed */
  uint32_t epoch;        /* RTC Unix seconds; 0 when the RTC is unset */
  uint16_t frames;       /* frames in this window (500) */
  uint16_t channels;     /* 4 */
  uint16_t samples[APP_ACQ_WINDOW_FRAMES * APP_ACQ_CH_MAX];  /* frame-major */
} app_acq_window_t;

typedef struct
{
  uint32_t windows;
  uint32_t samples;
  uint32_t samples_dropped;  /* DMA ring overrun (sampler too slow) */
  uint32_t windows_dropped;  /* window ring full (sender behind / stopped) */
  uint32_t windows_queued;
  uint32_t rate_hz;
  uint32_t channels;
  uint32_t running;
  uint32_t tim_triggers;
} app_acq_stats_t;

/* Peripherals only - call from main() before the scheduler starts. */
void app_acq_system_init(void);

/* ThreadX init hooks, from tx_application_define(). */
void app_acq_thread_init(void);
void app_acq_sampler_entry(ULONG input);

int  app_acq_start(void);
void app_acq_stop(void);
int  app_acq_running(void);
void app_acq_get_stats(app_acq_stats_t *out);

/* Consumer side (telemetry sender): peek returns the next complete window,
   still owned by the ring, or NULL; release() frees it. */
const app_acq_window_t *app_acq_window_peek(void);
void app_acq_window_release(void);

/* 1 while the telemetry sender wants windows; the sampler only fills the
   window ring when set (otherwise it just counts samples). */
extern volatile uint32_t app_acq_window_wanted;

/* Interrupt-side hooks (called from stm32h7xx_it.c). */
void app_acq_dma_event(int first_half);
void app_acq_tim_event(void);
void app_acq_irq_handler(void);

#endif
