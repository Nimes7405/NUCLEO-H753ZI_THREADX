#include "app_watchdog.h"
#include "app_log.h"
#include "app_stacks.h"

IWDG_HandleTypeDef hiwdg;

static const char *const hb_names[APP_HB_COUNT] = {
    "monitor", "console", "sampler", "writer", "usb_rx", "usb_tx"};

static volatile uint32_t hb_count[APP_HB_COUNT];
static volatile uint8_t hb_sim_stall[APP_HB_COUNT];
static uint32_t hb_last[APP_HB_COUNT];
static uint32_t hb_stall_ms[APP_HB_COUNT];
static uint32_t feed_count;
static uint32_t feed_acc_ms;
static int stall_reported;
static int wdg_up;

void app_hb_mark(app_hb_id_t id)
{
  if ((id >= APP_HB_COUNT) || (hb_sim_stall[id] != 0U))
  {
    return;
  }
  hb_count[id]++;
}

uint32_t app_hb_get(app_hb_id_t id)
{
  if (id >= APP_HB_COUNT)
  {
    return 0U;
  }
  return hb_count[id];
}

const char *app_hb_name(app_hb_id_t id)
{
  if (id >= APP_HB_COUNT)
  {
    return "?";
  }
  return hb_names[id];
}

void app_hb_set_stall(app_hb_id_t id, int on)
{
  if (id >= APP_HB_COUNT)
  {
    return;
  }
  hb_sim_stall[id] = (on != 0) ? 1U : 0U;
}

void app_watchdog_init(void)
{
  __HAL_RCC_LSI_ENABLE();
  while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSIRDY) == 0U)
  {
  }

  /* Keep the watchdog running while the core is halted by a debugger. */
  __HAL_DBGMCU_FREEZE_IWDG1();

  hiwdg.Instance = IWDG1;
  hiwdg.Init.Prescaler = IWDG_PRESCALER_32;
  hiwdg.Init.Reload = 3999U; /* 32 * 4000 / 32000 Hz = 4.0 s */
  hiwdg.Init.Window = IWDG_WINDOW_DISABLE;
  if (HAL_IWDG_Init(&hiwdg) != HAL_OK)
  {
    Error_Handler();
  }

  for (uint32_t i = 0U; i < (uint32_t)APP_HB_COUNT; i++)
  {
    hb_last[i] = hb_count[i];
    hb_stall_ms[i] = 0U;
  }
  feed_count = 0U;
  feed_acc_ms = 0U;
  stall_reported = 0;
  wdg_up = 1;
}

void app_watchdog_kick(void)
{
  if (wdg_up != 0)
  {
    feed_acc_ms = 0U;
    (void)HAL_IWDG_Refresh(&hiwdg);
  }
}

int app_watchdog_poll(void)
{
  int stalled = 0;

  for (uint32_t i = 1U; i < (uint32_t)APP_HB_COUNT; i++)
  {
    if (hb_count[i] != hb_last[i])
    {
      hb_last[i] = hb_count[i];
      hb_stall_ms[i] = 0U;
    }
    else if (hb_stall_ms[i] < APP_HB_STALL_MS)
    {
      hb_stall_ms[i] += APP_MONITOR_PERIOD_MS;
    }

    if (hb_stall_ms[i] >= APP_HB_STALL_MS)
    {
      stalled = 1;
    }
  }

  if (app_stacks_any_overflow() != 0)
  {
    stalled = 1;
  }

  if (stalled != 0)
  {
    if (stall_reported == 0)
    {
      /* Leave the fault in the backup domain so the next boot can append it to
         BOOT.LOG on the card (standalone runs have no console attached). */
      for (uint32_t i = 1U; i < (uint32_t)APP_HB_COUNT; i++)
      {
        if (hb_stall_ms[i] >= APP_HB_STALL_MS)
        {
          RTC->BKP6R = i;
          RTC->BKP7R = hb_stall_ms[i];
          app_log_printf("WATCHDOG stall=%s no-heartbeat=%lums; stop feeding IWDG\r\n",
                         hb_names[i], (unsigned long)hb_stall_ms[i]);
        }
      }
      int overflow_id = app_stacks_overflow_id();
      if (overflow_id >= 0)
      {
        RTC->BKP8R = (uint32_t)overflow_id + 1U;
        RTC->BKP9R = app_stacks_first_byte((app_stack_id_t)overflow_id);
        app_log_printf("WATCHDOG stack-canary-overwritten name=%s first=0x%02x; stop feeding IWDG\r\n",
                       hb_names[overflow_id],
                       app_stacks_first_byte((app_stack_id_t)overflow_id));
      }
      HAL_GPIO_WritePin(APP_LED_RED_GPIO_Port, APP_LED_RED_Pin, GPIO_PIN_SET);
      stall_reported = 1;
    }
    return 0;
  }

  /* Healthy again: a stall that recovered must not leave the fault LED on,
     otherwise the indicator cannot be told apart from a latched failure. */
  if (stall_reported != 0)
  {
    stall_reported = 0;
    HAL_GPIO_WritePin(APP_LED_RED_GPIO_Port, APP_LED_RED_Pin, GPIO_PIN_RESET);
  }

  feed_acc_ms += APP_MONITOR_PERIOD_MS;
  if (feed_acc_ms >= APP_WDG_FEED_MS)
  {
    feed_acc_ms = 0U;
    if (HAL_IWDG_Refresh(&hiwdg) == HAL_OK)
    {
      feed_count++;
    }
  }
  return 1;
}

uint32_t app_watchdog_feed_count(void)
{
  return feed_count;
}
