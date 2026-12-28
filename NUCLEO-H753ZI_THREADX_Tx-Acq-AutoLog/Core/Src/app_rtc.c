#include "app_rtc.h"
#include "app_log.h"

#include "main.h"

#include <stdio.h>

/*
 * The calendar is kept in year/month/day form because the RTC's BCD registers
 * are civil, not an epoch. Conversions here are the usual days-from-civil
 * algorithm, valid for 2000-03-01 onward, which is all a data logger needs.
 */

#define RTC_BKP_MAGIC   0x52435431U   /* "RCT1" */
#define LSE_STARTUP_MS  2000U

typedef enum
{
  RTC_SRC_NONE = 0U,
  RTC_SRC_LSE,
  RTC_SRC_LSI
} app_rtc_source_t;

static RTC_HandleTypeDef hrtc;
/* Counts boots where the prescaler had to be rewritten; non-zero means the
   calendar was running fast before this boot. */
static uint32_t prer_repaired;

static void rtc_expected_prediv(app_rtc_source_t source, uint32_t *async,
                                uint32_t *sync);
static void rtc_force_prediv(uint32_t async, uint32_t sync);
static uint32_t rtc_ready;
static app_rtc_source_t rtc_source;

static int rtc_is_leap(uint32_t y)
{
  return (((y % 4U) == 0U) && ((y % 100U) != 0U)) || ((y % 400U) == 0U);
}

static uint32_t rtc_days_in_month(uint32_t y, uint32_t m)
{
  static const uint8_t days[12] = {31U, 28U, 31U, 30U, 31U, 30U,
                                   31U, 31U, 30U, 31U, 30U, 31U};

  if ((m < 1U) || (m > 12U))
  {
    return 0U;
  }
  if ((m == 2U) && (rtc_is_leap(y) != 0))
  {
    return 29U;
  }
  return days[m - 1U];
}

/* Days since 2000-01-01 for a civil date. */
static uint32_t rtc_days_from_civil(uint32_t y, uint32_t m, uint32_t d)
{
  uint32_t days = 0U;

  for (uint32_t year = APP_RTC_EPOCH_BASE_YEAR; year < y; year++)
  {
    days += (rtc_is_leap(year) != 0) ? 366U : 365U;
  }
  for (uint32_t month = 1U; month < m; month++)
  {
    days += rtc_days_in_month(y, month);
  }
  return days + (d - 1U);
}

static void rtc_civil_from_days(uint32_t days, uint32_t *y, uint32_t *m,
                                uint32_t *d)
{
  uint32_t year = APP_RTC_EPOCH_BASE_YEAR;
  uint32_t month = 1U;

  for (;;)
  {
    uint32_t in_year = (rtc_is_leap(year) != 0) ? 366U : 365U;

    if (days < in_year)
    {
      break;
    }
    days -= in_year;
    year++;
  }

  for (;;)
  {
    uint32_t in_month = rtc_days_in_month(year, month);

    if (days < in_month)
    {
      break;
    }
    days -= in_month;
    month++;
  }

  *y = year;
  *m = month;
  *d = days + 1U;
}

static uint8_t rtc_bcd(uint32_t v)
{
  return (uint8_t)(((v / 10U) << 4) | (v % 10U));
}

static uint32_t rtc_unbcd(uint8_t v)
{
  return ((uint32_t)(v >> 4) * 10U) + (uint32_t)(v & 0x0FU);
}

static int rtc_clock_config(app_rtc_source_t source)
{
  RCC_OscInitTypeDef osc = {0};
  RCC_PeriphCLKInitTypeDef pclk = {0};

  osc.PLL.PLLState = RCC_PLL_NONE;

  if (source == RTC_SRC_LSE)
  {
    osc.OscillatorType = RCC_OSCILLATORTYPE_LSE;
    osc.LSEState = RCC_LSE_ON;
    pclk.RTCClockSelection = RCC_RTCCLKSOURCE_LSE;
  }
  else
  {
    osc.OscillatorType = RCC_OSCILLATORTYPE_LSI;
    osc.LSIState = RCC_LSI_ON;
    pclk.RTCClockSelection = RCC_RTCCLKSOURCE_LSI;
  }

  if (HAL_RCC_OscConfig(&osc) != HAL_OK)
  {
    return -1;
  }

  if (source == RTC_SRC_LSE)
  {
    /* Wait for the crystal; a missing one must not wedge the start-up. */
    uint32_t start = HAL_GetTick();

    while (__HAL_RCC_GET_FLAG(RCC_FLAG_LSERDY) == 0U)
    {
      if ((HAL_GetTick() - start) > LSE_STARTUP_MS)
      {
        return -2;
      }
    }
  }

  pclk.PeriphClockSelection = RCC_PERIPHCLK_RTC;
  if (HAL_RCCEx_PeriphCLKConfig(&pclk) != HAL_OK)
  {
    return -3;
  }
  return 0;
}

int app_rtc_init(void)
{
  RTC_DateTypeDef date;
  RTC_TimeTypeDef time;
  uint32_t warm;

  /* Without a VBAT cell the whole backup domain starts from scratch, so the
     magic value tells a cold start from a warm reset of a running calendar. */
  warm = (RTC->BKP0R == RTC_BKP_MAGIC) ? 1U : 0U;

  HAL_PWR_EnableBkUpAccess();
  __HAL_RCC_RTC_ENABLE();
  __HAL_RCC_RTC_CLK_ENABLE();

  /* The handle must be filled on both paths: every HAL_RTC_GetTime() reads
     through hrtc.Instance, and a zero handle made it read the ITCM at address
     0 and report a plausible but invented 2029 date after a warm reset. */
  hrtc.Instance = RTC;
  hrtc.Init.HourFormat = RTC_HOURFORMAT_24;
  hrtc.Init.OutPut = RTC_OUTPUT_DISABLE;
  hrtc.Init.OutPutPolarity = RTC_OUTPUT_POLARITY_HIGH;
  hrtc.Init.OutPutType = RTC_OUTPUT_TYPE_OPENDRAIN;

  if (warm != 0U)
  {
    /* Keep the calendar that is already ticking. HAL_RTC_Init() checks INITS
       and then leaves PRER and TR/DR untouched, so it is safe to call and it
       is how the handle reaches HAL_RTC_STATE_READY. */
    switch (__HAL_RCC_GET_RTC_SOURCE())
    {
      case RCC_RTCCLKSOURCE_LSE: rtc_source = RTC_SRC_LSE; break;
      case RCC_RTCCLKSOURCE_LSI: rtc_source = RTC_SRC_LSI; break;
      default: rtc_source = RTC_SRC_NONE; break;
    }

    /* Fill the predivider fields even though the calendar is already running:
       HAL_RTC_Init() only skips PRER while INITS is set, and if it ever finds
       INITS cleared it would otherwise program the zeros this struct starts
       with, which is exactly how this board ended up counting at 32.768 kHz. */
    {
      uint32_t warm_async = 127U;
      uint32_t warm_sync = 255U;

      rtc_expected_prediv(rtc_source, &warm_async, &warm_sync);
      hrtc.Init.AsynchPrediv = warm_async;
      hrtc.Init.SynchPrediv = warm_sync;
    }
  }
  else if (rtc_clock_config(RTC_SRC_LSE) == 0)
  {
    rtc_source = RTC_SRC_LSE;
    /* (127+1) * (255+1) = 32768 -> 1 Hz. */
    hrtc.Init.AsynchPrediv = 127U;
    hrtc.Init.SynchPrediv = 255U;
  }
  else if (rtc_clock_config(RTC_SRC_LSI) == 0)
  {
    rtc_source = RTC_SRC_LSI;
    /* LSI is nominally 32 kHz: (127+1) * (249+1) = 32000 -> 1 Hz. */
    hrtc.Init.AsynchPrediv = 127U;
    hrtc.Init.SynchPrediv = 249U;
  }
  else
  {
    rtc_source = RTC_SRC_NONE;
    return -1;
  }

  if (HAL_RTC_Init(&hrtc) != HAL_OK)
  {
    rtc_source = RTC_SRC_NONE;
    return -2;
  }

  /* Verify the prescaler instead of trusting the HAL: with INITS already set it
     skips PRER entirely, so a value written by an earlier boot (or by a run
     that reached HAL_RTC_Init with zeroed fields) is kept and the calendar runs
     thousands of times too fast. */
  {
    uint32_t want_async;
    uint32_t want_sync;
    uint32_t want;

    rtc_expected_prediv(rtc_source, &want_async, &want_sync);
    want = (want_async << RTC_PRER_PREDIV_A_Pos) | (want_sync & RTC_PRER_PREDIV_S);
    if (RTC->PRER != want)
    {
      app_log_printf("rtc: PRER=0x%08lx expected 0x%08lx, repairing\r\n",
                     (unsigned long)RTC->PRER, (unsigned long)want);
      rtc_force_prediv(want_async, want_sync);
      prer_repaired++;
    }
  }

  if (warm != 0U)
  {
    rtc_ready = 1U;
    return 0;
  }

  /* Start at the epoch base so unset timestamps are obvious in the log. */
  date.Year = (uint8_t)0U;
  date.Month = RTC_MONTH_JANUARY;
  date.Date = 1U;
  date.WeekDay = RTC_WEEKDAY_SATURDAY;
  (void)HAL_RTC_SetDate(&hrtc, &date, RTC_FORMAT_BCD);

  time.Hours = 0U;
  time.Minutes = 0U;
  time.Seconds = 0U;
  time.TimeFormat = RTC_HOURFORMAT_24;
  time.DayLightSaving = RTC_DAYLIGHTSAVING_NONE;
  time.StoreOperation = RTC_STOREOPERATION_RESET;
  if (HAL_RTC_SetTime(&hrtc, &time, RTC_FORMAT_BCD) != HAL_OK)
  {
    rtc_source = RTC_SRC_NONE;
    return -3;
  }

  RTC->BKP0R = RTC_BKP_MAGIC;
  rtc_ready = 1U;
  return 0;
}

int app_rtc_ready(void)
{
  return (rtc_ready != 0U) ? 1 : 0;
}

/* Civil date/time of the RTC registers. */
/* Expected prescaler for a source. Consulted on every boot: a wrong PRER makes
   the calendar run at 32.768 kHz instead of 1 Hz, and HAL_RTC_Init() will not
   touch it once INITS is set, so the wrong value survives forever. */
static void rtc_expected_prediv(app_rtc_source_t source, uint32_t *async,
                                uint32_t *sync)
{
  if (source == RTC_SRC_LSI)
  {
    *async = 127U;
    *sync = 249U;      /* (127+1)*(249+1) = 32000 */
  }
  else
  {
    *async = 127U;
    *sync = 255U;      /* (127+1)*(255+1) = 32768 */
  }
}

/* Reprogram PRER: write-protection off, init mode in, write, out. TR/DR keep
   running so this does not clear the calendar, only the sub-second counter. */
static void rtc_force_prediv(uint32_t async, uint32_t sync)
{
  RTC->WPR = 0xCAU;
  RTC->WPR = 0x53U;
  RTC->ISR |= RTC_ISR_INIT;
  while ((RTC->ISR & RTC_ISR_INITF) == 0U)
  {
  }
  RTC->PRER = (async << RTC_PRER_PREDIV_A_Pos) | (sync & RTC_PRER_PREDIV_S);
  RTC->ISR &= ~RTC_ISR_INIT;
  RTC->WPR = 0xFFU;
}

static int rtc_read_civil_ms(uint32_t *y, uint32_t *m, uint32_t *d, uint32_t *hh,
                             uint32_t *mm, uint32_t *ss, uint32_t *ms_out)
{
  RTC_DateTypeDef date;
  RTC_TimeTypeDef time;
  uint32_t prev_sec = 0U;
  uint32_t prev_ms = 0U;
  uint32_t got = 0U;

  if (rtc_ready == 0U)
  {
    return -1;
  }

  for (uint32_t tries = 0U; tries < 4U; tries++)
  {
    uint32_t sec;
    uint32_t ms;

    if ((HAL_RTC_GetTime(&hrtc, &time, RTC_FORMAT_BCD) != HAL_OK) ||
        (HAL_RTC_GetDate(&hrtc, &date, RTC_FORMAT_BCD) != HAL_OK))
    {
      return -1;
    }

    sec = rtc_unbcd(time.Seconds);
    if ((time.SecondFraction == 0U) || (time.SubSeconds > time.SecondFraction))
    {
      ms = 0U;
    }
    else
    {
      /* HAL formula: fraction = (SecondFraction - SubSeconds) / (SecondFraction + 1). */
      ms = ((time.SecondFraction - time.SubSeconds) * 1000U) /
           (time.SecondFraction + 1U);
    }

    /* A read that straddles the second rollover returns the new second with
       the old sub-second counter (or vice versa). Two consecutive reads with
       the same second and a non-decreasing millisecond value prove coherent. */
    if ((got != 0U) && (sec == prev_sec) && (ms >= prev_ms))
    {
      *y = APP_RTC_EPOCH_BASE_YEAR + rtc_unbcd(date.Year);
      *m = rtc_unbcd(date.Month);
      *d = rtc_unbcd(date.Date);
      *hh = rtc_unbcd(time.Hours);
      *mm = rtc_unbcd(time.Minutes);
      *ss = sec;
      *ms_out = ms;
      return 0;
    }
    prev_sec = sec;
    prev_ms = ms;
    got = 1U;
  }

  /* Fall back to the last read rather than failing the timestamp. */
  *y = APP_RTC_EPOCH_BASE_YEAR + rtc_unbcd(date.Year);
  *m = rtc_unbcd(date.Month);
  *d = rtc_unbcd(date.Date);
  *hh = rtc_unbcd(time.Hours);
  *mm = rtc_unbcd(time.Minutes);
  *ss = prev_sec;
  *ms_out = prev_ms;
  return 0;
}

static int rtc_read_civil(uint32_t *y, uint32_t *m, uint32_t *d, uint32_t *hh,
                          uint32_t *mm, uint32_t *ss)
{
  uint32_t ms;
  return rtc_read_civil_ms(y, m, d, hh, mm, ss, &ms);
}

static uint32_t rtc_local_to_unix(uint32_t y, uint32_t m, uint32_t d, uint32_t hh,
                                  uint32_t mm, uint32_t ss)
{
  int64_t epoch = (int64_t)rtc_days_from_civil(y, m, d) * 86400 +
                  (int64_t)(hh * 3600U + mm * 60U + ss);
  epoch += (int64_t)APP_RTC_UNIX_BASE_2000;
  epoch -= (int64_t)APP_RTC_UTC_OFFSET_S;
  return (uint32_t)epoch;
}

uint32_t app_rtc_epoch(void)
{
  uint32_t y, m, d, hh, mm, ss;

  if (rtc_read_civil(&y, &m, &d, &hh, &mm, &ss) != 0)
  {
    return 0U;
  }
  return rtc_local_to_unix(y, m, d, hh, mm, ss);
}

int app_rtc_timestamp(uint32_t *epoch, uint32_t *ms)
{
  uint32_t y, m, d, hh, mm, ss, sub_ms;

  if ((epoch == NULL) || (ms == NULL) || (rtc_read_civil_ms(&y, &m, &d, &hh, &mm, &ss, &sub_ms) != 0))
  {
    if (epoch != NULL) { *epoch = 0U; }
    if (ms != NULL) { *ms = 0U; }
    return -1;
  }
  *epoch = rtc_local_to_unix(y, m, d, hh, mm, ss);
  *ms = sub_ms;
  return 0;
}

int app_rtc_set(uint32_t year, uint32_t month, uint32_t day, uint32_t hour,
                uint32_t minute, uint32_t second)
{
  RTC_DateTypeDef date;
  RTC_TimeTypeDef time;

  if (rtc_ready == 0U)
  {
    return -1;
  }
  if ((year < APP_RTC_EPOCH_BASE_YEAR) || (year > (APP_RTC_EPOCH_BASE_YEAR + 199U)) ||
      (month < 1U) || (month > 12U) || (day < 1U) ||
      (day > rtc_days_in_month(year, month)) ||
      (hour > 23U) || (minute > 59U) || (second > 59U))
  {
    return -2;
  }

  date.Year = rtc_bcd(year - APP_RTC_EPOCH_BASE_YEAR);
  date.Month = rtc_bcd(month);
  date.Date = rtc_bcd(day);
  date.WeekDay = RTC_WEEKDAY_MONDAY;   /* not used by the log */
  if (HAL_RTC_SetDate(&hrtc, &date, RTC_FORMAT_BCD) != HAL_OK)
  {
    return -3;
  }

  time.Hours = rtc_bcd(hour);
  time.Minutes = rtc_bcd(minute);
  time.Seconds = rtc_bcd(second);
  time.TimeFormat = RTC_HOURFORMAT_24;
  time.DayLightSaving = RTC_DAYLIGHTSAVING_NONE;
  time.StoreOperation = RTC_STOREOPERATION_RESET;
  if (HAL_RTC_SetTime(&hrtc, &time, RTC_FORMAT_BCD) != HAL_OK)
  {
    return -4;
  }
  return 0;
}

static uint32_t rtc_parse_num(const char **p, uint32_t digits, int *ok)
{
  uint32_t v = 0U;

  for (uint32_t i = 0U; i < digits; i++)
  {
    char c = **p;

    if ((c < '0') || (c > '9'))
    {
      *ok = 0;
      return 0U;
    }
    v = (v * 10U) + (uint32_t)(c - '0');
    (*p)++;
  }
  return v;
}

int app_rtc_set_from_string(const char *text)
{
  const char *p = text;
  int ok = 1;
  uint32_t year, month, day, hour, minute, second;

  while (*p == ' ')
  {
    p++;
  }

  year = rtc_parse_num(&p, 4U, &ok);
  if ((ok == 0) || (*p != '-'))
  {
    return -1;
  }
  p++;
  month = rtc_parse_num(&p, 2U, &ok);
  if ((ok == 0) || (*p != '-'))
  {
    return -1;
  }
  p++;
  day = rtc_parse_num(&p, 2U, &ok);
  if (ok == 0)
  {
    return -1;
  }

  while ((*p == ' ') || (*p == 'T') || (*p == 't'))
  {
    p++;
  }

  hour = rtc_parse_num(&p, 2U, &ok);
  if ((ok == 0) || (*p != ':'))
  {
    return -1;
  }
  p++;
  minute = rtc_parse_num(&p, 2U, &ok);
  if ((ok == 0) || (*p != ':'))
  {
    return -1;
  }
  p++;
  second = rtc_parse_num(&p, 2U, &ok);
  if (ok == 0)
  {
    return -1;
  }

  return app_rtc_set(year, month, day, hour, minute, second);
}

void app_rtc_format_epoch(uint32_t epoch, char *out, uint32_t size)
{
  int64_t local;
  uint32_t y, m, d;
  uint32_t sec;

  if ((out == NULL) || (size == 0U))
  {
    return;
  }

  local = (int64_t)epoch + (int64_t)APP_RTC_UTC_OFFSET_S -
          (int64_t)APP_RTC_UNIX_BASE_2000;
  if (local < 0)
  {
    local = 0;
  }
  sec = (uint32_t)local;

  rtc_civil_from_days(sec / 86400U, &y, &m, &d);
  (void)snprintf(out, size, "%04lu-%02lu-%02lu %02lu:%02lu:%02lu",
                 (unsigned long)y, (unsigned long)m, (unsigned long)d,
                 (unsigned long)((sec % 86400U) / 3600U),
                 (unsigned long)(((sec % 86400U) % 3600U) / 60U),
                 (unsigned long)(sec % 60U));
}

void app_rtc_format(char *out, uint32_t size)
{
  app_rtc_format_epoch(app_rtc_epoch(), out, size);
}

void app_rtc_report(void)
{
  char stamp[24];
  const char *src = "none";

  if (rtc_source == RTC_SRC_LSE)
  {
    src = "lse(32.768kHz)";
  }
  else if (rtc_source == RTC_SRC_LSI)
  {
    src = "lsi(~32kHz,drifts)";
  }

  if (rtc_ready == 0U)
  {
    app_log_printf("RTC ready=0 source=%s\r\n", src);
    return;
  }

  app_rtc_format(stamp, sizeof(stamp));
  app_log_printf("RTC ready=1 source=%s time=%s epoch=%lu\r\n",
                 src, stamp, (unsigned long)app_rtc_epoch());

  /* A wrong PRER makes the calendar useless, so show what it actually is
     instead of only asserting that the driver is running. */
  {
    uint32_t want_async;
    uint32_t want_sync;
    uint32_t want;

    rtc_expected_prediv(rtc_source, &want_async, &want_sync);
    want = (want_async << RTC_PRER_PREDIV_A_Pos) | (want_sync & RTC_PRER_PREDIV_S);
    app_log_printf("RTC prer=0x%08lx expected=0x%08lx repaired=%lu bdcr=0x%08lx\r\n",
                   (unsigned long)RTC->PRER, (unsigned long)want,
                   (unsigned long)prer_repaired, (unsigned long)RCC->BDCR);
  }
}
