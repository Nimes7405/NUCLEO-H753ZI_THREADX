#ifndef APP_ACQ_H
#define APP_ACQ_H

#include <stdint.h>
#include "tx_api.h"

#define APP_ACQ_CH_MAX          4U
#define APP_ACQ_WINDOW_FRAMES   500U
#define APP_ACQ_RATE_HZ         10000U
#define APP_ACQ_FILE_MAX_BYTES  (64U * 1024U)
/* Flush the medium every N window records (20 = 1 s at 20 win/s) instead of
   once per 50 ms record; rotation and stop still flush/close immediately. */
#define APP_ACQ_FLUSH_ROWS      20U

typedef struct
{
  uint32_t index;
  uint32_t epoch;      /* RTC seconds when the window closed */
  uint32_t ms;         /* sub-second part, 0..999 HAL ticks */
  uint32_t count;      /* frames in this window */
  uint32_t channels;
  uint32_t min[APP_ACQ_CH_MAX];
  uint32_t max[APP_ACQ_CH_MAX];
  uint32_t avg[APP_ACQ_CH_MAX];
} acq_record_t;

typedef struct
{
  uint32_t windows;
  uint32_t samples;
  uint32_t drops;
  uint32_t files;
  uint32_t media_errors;
  uint32_t rate_hz;
  uint32_t channels;
  uint32_t running;
  uint32_t tim_triggers;
} app_acq_stats_t;

void app_acq_system_init(void);          /* hardware only, before the scheduler */
void app_acq_thread_init(void);          /* ThreadX objects, from tx_application_define */
int  app_acq_start(void);
void app_acq_stop(void);
int  app_acq_running(void);
void app_acq_sampler_entry(ULONG input);
void app_acq_writer_entry(ULONG input);
void app_acq_get_stats(app_acq_stats_t *out);
void app_acq_report(void);
/* 0 = RAM disk, 1 = SPI microSD. Refused while capturing. */
int  app_acq_set_target(int target);
const char *app_acq_target_name(void);

/* Next LOGnnnn.CSV index; used by the automatic logger to continue numbering
   on the card across power cycles instead of overwriting LOG0000.CSV. */
uint32_t app_acq_get_file_index(void);
void app_acq_set_file_index(uint32_t index);
void app_acq_queue_report(void);

/* Interrupt-side hooks (called from stm32h7xx_it.c). */
void app_acq_dma_event(int first_half);
void app_acq_tim_event(void);
void app_acq_irq_handler(void);

/* Known-signal helpers: DAC1_OUT1 drives PA4, ADC1_INP18 reads the same pad. */
int  app_acq_dac_set(uint32_t code);
int  app_acq_loopback_read(uint32_t *raw);
/* Polled 16-bit read of one ADC channel on ADC2, averaged over 8 samples.
   Lets any header pin be measured against a known external voltage. */
int  app_acq_level_read(uint32_t channel, uint32_t *avg);

/* The three on-board internal channels on ADC3: no external parts needed. */
typedef struct
{
  uint32_t vdda_mv;      /* derived from VREFINT */
  uint32_t vbat_mv;      /* VBAT pin x4; this board ties VBAT to VDD */
  int      temp_c;       /* die temperature */
  uint32_t vrefint_raw;
  uint32_t ts_raw;
  uint32_t vbat_raw;
} app_acq_house_t;

int app_acq_house_read(app_acq_house_t *out);

#endif
