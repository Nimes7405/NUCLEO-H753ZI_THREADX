#include "app_autolog.h"
#include "app_config.h"
#include "app_acq.h"
#include "app_fxsd.h"
#include "app_media.h"
#include "app_rtc.h"
#include "app_watchdog.h"
#include "app_log.h"
#include "main.h"

#include <stdio.h>
#include <string.h>

/* Backup-domain session state: RTC->BKP0R is the RTC magic; these survive a
   reset or a power cycle while the VBAT cell keeps the backup domain alive. */
#define AUTOLOG_BKP_MAGIC   0x41555431U   /* "AUT1" */

static app_autolog_state_t state = APP_AUTOLOG_IDLE;
static volatile int pending_press;
static int ready;
static int resume_pending;
static int bootlog_done;
static uint32_t start_tick;
static uint32_t duration_ticks;
static uint32_t deadline_epoch;

/* Button debounce: the monitor polls every 100 ms, so 50 ms of stable level
   is enough to reject a bounce without needing an EXTI interrupt. */
static int btn_raw_prev;
static int btn_stable;
static uint32_t btn_change_ms;

static app_autolog_state_t led_last_state;
static uint32_t led_last_tick;
static int led_initialized;

static int button_read_raw(void)
{
  int p1 = (HAL_GPIO_ReadPin(USER_BTN1_GPIO_PORT, USER_BTN1_PIN) == GPIO_PIN_SET) ? 1 : 0;
  int p2 = (HAL_GPIO_ReadPin(USER_BTN2_GPIO_PORT, USER_BTN2_PIN) == GPIO_PIN_SET) ? 1 : 0;
  return ((p1 != 0) || (p2 != 0)) ? 1 : 0;
}

/* Returns 1 once on the released -> pressed transition. */
static int button_press_event(void)
{
  int raw = button_read_raw();
  uint32_t now = HAL_GetTick();

  if (raw != btn_raw_prev)
  {
    btn_raw_prev = raw;
    btn_change_ms = now;
    return 0;
  }
  if ((uint32_t)(now - btn_change_ms) < APP_AUTOLOG_DEBOUNCE_MS)
  {
    return 0;
  }
  if (raw == btn_stable)
  {
    return 0;
  }
  btn_stable = raw;
  return (raw != 0) ? 1 : 0;
}

static void autolog_session_save(uint32_t start_epoch, uint32_t deadline)
{
  HAL_PWR_EnableBkUpAccess();
  RTC->BKP2R = start_epoch;
  RTC->BKP3R = deadline;
  __DMB();
  RTC->BKP1R = AUTOLOG_BKP_MAGIC;
}

static void autolog_session_clear(void)
{
  HAL_PWR_EnableBkUpAccess();
  RTC->BKP1R = 0U;
  RTC->BKP2R = 0U;
  RTC->BKP3R = 0U;
}

static int autolog_begin(uint32_t start_epoch, uint32_t deadline,
                         uint32_t remaining_s, int is_resume)
{
  uint32_t max_index = 0U;
  int scan;

  if (app_media_owner_is_host() != 0)
  {
    app_log_printf("AUTOLOG: refused, card is handed to the host (media fw first)\r\n");
    return -1;
  }

  /* At boot con_entry already mounted the SD card; only initialise/mount when
     the target is not the card (RAM fallback) or the volume is not mounted. */
  if ((strcmp(app_acq_target_name(), "sd") != 0) ||
      (app_fxsd_mounted_ready() != 0))
  {
    app_watchdog_kick();
    if (app_acq_set_target(1) != 0)
    {
      app_log_printf("AUTOLOG: SD card unavailable, not starting\r\n");
      return -1;
    }
    app_watchdog_kick();
  }

  /* Continue LOGnnnn.CSV numbering from what is already on the card, so a
     reset or power cycle between sessions never overwrites earlier data. */
  app_watchdog_kick();
  scan = app_fxsd_log_max_index(&max_index);
  app_watchdog_kick();
  if (scan < 0)
  {
    app_log_printf("AUTOLOG: card directory scan failed (%d), not starting\r\n", scan);
    return -1;
  }
  app_acq_set_file_index((scan > 0) ? (max_index + 1U) : 0U);

  if (app_acq_start() != 0)
  {
    app_log_printf("AUTOLOG: acq start failed\r\n");
    return -1;
  }
  app_watchdog_kick();

  start_tick = tx_time_get();
  if (remaining_s == 0U)
  {
    remaining_s = 1U;
  }
  duration_ticks = remaining_s * APP_TICK_HZ;
  deadline_epoch = deadline;
  state = APP_AUTOLOG_RUNNING;

  if (deadline != 0U)
  {
    autolog_session_save(start_epoch, deadline);
  }

  if (is_resume != 0)
  {
    app_log_printf("AUTOLOG: resume %lu s remaining (deadline epoch=%lu) -> %s, first file LOG%04lu.CSV\r\n",
                   (unsigned long)remaining_s,
                   (unsigned long)deadline,
                   app_acq_target_name(),
                   (unsigned long)app_acq_get_file_index());
  }
  else
  {
    app_log_printf("AUTOLOG: start %lu s -> %s, first file LOG%04lu.CSV\r\n",
                   (unsigned long)remaining_s,
                   app_acq_target_name(),
                   (unsigned long)app_acq_get_file_index());
  }
  return 0;
}

static int autolog_start(void)
{
  uint32_t now_epoch = app_rtc_epoch();
  uint32_t dur_s = (uint32_t)((APP_AUTOLOG_DURATION_MS + 999UL) / 1000UL);
  uint32_t deadline = (now_epoch != 0U) ? (now_epoch + dur_s) : 0U;

  return autolog_begin(now_epoch, deadline, dur_s, 0);
}

static void autolog_stop(const char *why)
{
  app_watchdog_kick();
  app_acq_stop();
  app_watchdog_kick();
  autolog_session_clear();
  deadline_epoch = 0U;
  state = APP_AUTOLOG_DONE;
  app_log_printf("AUTOLOG: stop (%s)\r\n", why);
  app_acq_report();
}

static void autolog_try_resume(void)
{
  uint32_t start_epoch;
  uint32_t deadline;
  uint32_t now_epoch;
  int32_t remaining;

  if (RTC->BKP1R != AUTOLOG_BKP_MAGIC)
  {
    return;
  }

  start_epoch = RTC->BKP2R;
  deadline = RTC->BKP3R;
  now_epoch = app_rtc_epoch();

  if ((deadline == 0U) || (now_epoch == 0U))
  {
    app_log_printf("AUTOLOG: resume skipped (RTC not ready)\r\n");
    autolog_session_clear();
    return;
  }

  remaining = (int32_t)(deadline - now_epoch);
  if ((int32_t)(deadline - start_epoch) <= 0)
  {
    app_log_printf("AUTOLOG: invalid saved session, cleared\r\n");
    autolog_session_clear();
    return;
  }
  if (remaining <= 0)
  {
    app_log_printf("AUTOLOG: saved session expired %ld s ago, cleared\r\n",
                   (long)-remaining);
    autolog_session_clear();
    state = APP_AUTOLOG_DONE;
    return;
  }

  app_log_printf("AUTOLOG: resuming saved session, %ld s left\r\n", (long)remaining);
  if (autolog_begin(start_epoch, deadline, (uint32_t)remaining, 1) != 0)
  {
    app_log_printf("AUTOLOG: resume failed, session cleared\r\n");
    autolog_session_clear();
  }
}

static void bootlog_append(void)
{
  char stamp[24];
  char line[256];
  char stall[64];
  char overflow[64];
  uint32_t rsr = RCC->RSR;
  uint32_t s_id = RTC->BKP6R;
  uint32_t s_ms = RTC->BKP7R;
  uint32_t ov_id = RTC->BKP8R;
  uint32_t ov_byte = RTC->BKP9R;
  int len;

  stall[0] = '\0';
  overflow[0] = '\0';
  if ((s_id >= 1U) && (s_id < (uint32_t)APP_HB_COUNT))
  {
    (void)snprintf(stall, sizeof(stall), " prev_stall=%s:%lums",
                   app_hb_name((app_hb_id_t)s_id), (unsigned long)s_ms);
  }
  if (ov_id >= 1U)
  {
    (void)snprintf(overflow, sizeof(overflow), " prev_stack=%s:0x%02lx",
                   app_hb_name((app_hb_id_t)(ov_id - 1U)),
                   (unsigned long)(ov_byte & 0xFFU));
  }

  app_rtc_format(stamp, sizeof(stamp));
  len = snprintf(line, sizeof(line),
                 "%s rsr=0x%08lx iwdg=%lu pin=%lu por=%lu sft=%lu%s%s\r\n",
                 stamp, (unsigned long)rsr,
                 (unsigned long)((rsr & RCC_RSR_IWDG1RSTF) ? 1U : 0U),
                 (unsigned long)((rsr & RCC_RSR_PINRSTF) ? 1U : 0U),
                 (unsigned long)((rsr & RCC_RSR_PORRSTF) ? 1U : 0U),
                 (unsigned long)((rsr & RCC_RSR_SFTRSTF) ? 1U : 0U),
                 stall, overflow);
  if (len <= 0)
  {
    return;
  }

  if ((app_media_owner_is_host() == 0) && (app_fxsd_is_mounted() != 0))
  {
    if (app_fxsd_lock_timeout(APP_MS_TO_TICKS(500U)) == 0)
    {
      int rc = app_fxsd_write_file("BOOT.LOG", line, 1);
      (void)app_fxsd_unlock();
      if (rc == 0)
      {
        RTC->BKP6R = 0U;
        RTC->BKP7R = 0U;
        RTC->BKP8R = 0U;
        RTC->BKP9R = 0U;
      }
    }
  }
}

static void led_update(uint32_t now)
{
  if ((led_initialized == 0) || (state != led_last_state))
  {
    led_initialized = 1;
    led_last_state = state;
    led_last_tick = now;
    if (state == APP_AUTOLOG_IDLE)
    {
      HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN, GPIO_PIN_RESET);
    }
    else
    {
      /* RUNNING blinks from "on"; DONE stays on. */
      HAL_GPIO_WritePin(LED1_GPIO_PORT, LED1_PIN, GPIO_PIN_SET);
    }
    return;
  }

  if (state == APP_AUTOLOG_DONE)
  {
    return;
  }

  uint32_t half = (state == APP_AUTOLOG_RUNNING)
                      ? APP_MS_TO_TICKS(APP_AUTOLOG_LED_RUN_MS)
                      : APP_MS_TO_TICKS(APP_AUTOLOG_LED_IDLE_MS);
  if ((uint32_t)(now - led_last_tick) >= half)
  {
    led_last_tick = now;
    HAL_GPIO_TogglePin(LED1_GPIO_PORT, LED1_PIN);
  }
}

void app_autolog_set_ready(void)
{
  if (duration_ticks == 0U)
  {
    duration_ticks = (uint32_t)(((uint64_t)APP_AUTOLOG_DURATION_MS * APP_TICK_HZ) / 1000U);
  }
  if (RTC->BKP1R == AUTOLOG_BKP_MAGIC)
  {
    resume_pending = 1;
  }
  ready = 1;

  if (bootlog_done == 0)
  {
    bootlog_done = 1;
    app_watchdog_kick();
    bootlog_append();
    app_watchdog_kick();
  }
}

void app_autolog_poll(void)
{
  uint32_t now = tx_time_get();

  if (ready != 0)
  {
    if (resume_pending != 0)
    {
      resume_pending = 0;
      app_watchdog_kick();
      autolog_try_resume();
      app_watchdog_kick();
    }

    int press = button_press_event();
    if (pending_press != 0)
    {
      pending_press = 0;
      press = 1;
    }
    if (press != 0)
    {
      if (state == APP_AUTOLOG_RUNNING)
      {
        autolog_stop("user key");
      }
      else
      {
        (void)autolog_start();
      }
    }

    if (state == APP_AUTOLOG_RUNNING)
    {
      /* Re-read the tick: the press handler above may just have started the
         session, and start_tick can be later than the `now` captured at the
         top of this poll (that underflow stopped it immediately). */
      now = tx_time_get();
      if (app_acq_running() == 0)
      {
        autolog_session_clear();
        deadline_epoch = 0U;
        state = APP_AUTOLOG_DONE;
        app_log_printf("AUTOLOG: stop (capture stopped externally)\r\n");
      }
      else
      {
        int expired = 0;

        if (deadline_epoch != 0U)
        {
          uint32_t now_epoch = app_rtc_epoch();
          if ((now_epoch != 0U) && (now_epoch >= deadline_epoch))
          {
            expired = 1;
          }
        }
        if ((expired == 0) && ((uint32_t)(now - start_tick) >= duration_ticks))
        {
          expired = 1;
        }
        if (expired != 0)
        {
          autolog_stop("duration reached");
        }
      }
    }
  }

  led_update(now);
}

app_autolog_state_t app_autolog_state(void)
{
  return state;
}

uint32_t app_autolog_remaining_s(void)
{
  if ((state != APP_AUTOLOG_RUNNING) || (duration_ticks == 0U))
  {
    return 0U;
  }
  if (deadline_epoch != 0U)
  {
    uint32_t now_epoch = app_rtc_epoch();
    if ((now_epoch != 0U) && (now_epoch < deadline_epoch))
    {
      return deadline_epoch - now_epoch;
    }
  }
  uint32_t elapsed = tx_time_get() - start_tick;
  if (elapsed >= duration_ticks)
  {
    return 0U;
  }
  return (duration_ticks - elapsed) / APP_TICK_HZ;
}

void app_autolog_report(void)
{
  static const char *const names[] = {"idle", "running", "done"};

  app_log_printf("AUTOLOG state=%s remaining=%lus duration=%lus target=%s next_file=LOG%04lu.CSV button=%d\r\n",
                 names[(state <= APP_AUTOLOG_DONE) ? (int)state : 0],
                 (unsigned long)app_autolog_remaining_s(),
                 (unsigned long)(APP_AUTOLOG_DURATION_MS / 1000UL),
                 app_acq_target_name(),
                 (unsigned long)app_acq_get_file_index(),
                 button_read_raw());
}

int app_autolog_start(void)
{
  if (ready == 0)
  {
    return -2;
  }
  if (state == APP_AUTOLOG_RUNNING)
  {
    return -3;
  }
  return autolog_start();
}

void app_autolog_stop(void)
{
  if (state == APP_AUTOLOG_RUNNING)
  {
    autolog_stop("console");
  }
}

void app_autolog_sim_press(void)
{
  pending_press = 1;
}
