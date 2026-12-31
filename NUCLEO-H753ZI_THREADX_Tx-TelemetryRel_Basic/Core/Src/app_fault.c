#include "app_fault.h"
#include "app_config.h"
#include "app_console.h"
#include "app_fxsd.h"
#include "app_rtc.h"
#include "main.h"

#include <stdio.h>
#include <string.h>

/* RTC backup register layout. BKP0R belongs to app_rtc (warm-start magic). */
#define FLT_BKP_MAGIC   1U
#define FLT_BKP_KIND    2U
#define FLT_BKP_PC      3U
#define FLT_BKP_LR      4U
#define FLT_BKP_XPSR    5U
#define FLT_BKP_CFSR    6U
#define FLT_BKP_HFSR    7U
#define FLT_BKP_MMFAR   8U
#define FLT_BKP_BFAR    9U
#define FLT_BKP_R0      10U
#define FLT_BKP_R1      11U
#define FLT_BKP_R2      12U
#define FLT_BKP_R3      13U
#define FLT_BKP_R12     14U
#define FLT_BKP_SP      15U
#define FLT_BKP_HB_ID   16U
#define FLT_BKP_HB_MS   17U
#define FLT_BKP_TICK    18U

#define APP_FAULT_MAGIC 0x464C5431UL   /* "FLT1" */

static app_fault_record_t last_record;
static int last_valid;
static uint32_t reset_flags;

static volatile uint32_t *bkp_reg(uint32_t n)
{
  switch (n)
  {
    case 1U:  return &RTC->BKP1R;
    case 2U:  return &RTC->BKP2R;
    case 3U:  return &RTC->BKP3R;
    case 4U:  return &RTC->BKP4R;
    case 5U:  return &RTC->BKP5R;
    case 6U:  return &RTC->BKP6R;
    case 7U:  return &RTC->BKP7R;
    case 8U:  return &RTC->BKP8R;
    case 9U:  return &RTC->BKP9R;
    case 10U: return &RTC->BKP10R;
    case 11U: return &RTC->BKP11R;
    case 12U: return &RTC->BKP12R;
    case 13U: return &RTC->BKP13R;
    case 14U: return &RTC->BKP14R;
    case 15U: return &RTC->BKP15R;
    case 16U: return &RTC->BKP16R;
    case 17U: return &RTC->BKP17R;
    case 18U: return &RTC->BKP18R;
    default:  return NULL;
  }
}

static void bkp_write(uint32_t n, uint32_t v)
{
  volatile uint32_t *r = bkp_reg(n);

  if (r != NULL)
  {
    *r = v;
  }
}

static uint32_t bkp_read(uint32_t n)
{
  volatile uint32_t *r = bkp_reg(n);

  return (r != NULL) ? *r : 0U;
}

void app_fault_init(void)
{
  reset_flags = RCC->RSR;
  RCC->RSR |= RCC_RSR_RMVF;      /* so the next boot reports only its own cause */

  HAL_PWR_EnableBkUpAccess();

  last_valid = 0;
  memset(&last_record, 0, sizeof(last_record));

  if (RTC->BKP1R == APP_FAULT_MAGIC)
  {
    last_record.kind   = bkp_read(FLT_BKP_KIND);
    last_record.pc     = bkp_read(FLT_BKP_PC);
    last_record.lr     = bkp_read(FLT_BKP_LR);
    last_record.xpsr   = bkp_read(FLT_BKP_XPSR);
    last_record.cfsr   = bkp_read(FLT_BKP_CFSR);
    last_record.hfsr   = bkp_read(FLT_BKP_HFSR);
    last_record.mmfar  = bkp_read(FLT_BKP_MMFAR);
    last_record.bfar   = bkp_read(FLT_BKP_BFAR);
    last_record.r0     = bkp_read(FLT_BKP_R0);
    last_record.r1     = bkp_read(FLT_BKP_R1);
    last_record.r2     = bkp_read(FLT_BKP_R2);
    last_record.r3     = bkp_read(FLT_BKP_R3);
    last_record.r12    = bkp_read(FLT_BKP_R12);
    last_record.sp     = bkp_read(FLT_BKP_SP);
    last_record.hb_id  = bkp_read(FLT_BKP_HB_ID);
    last_record.hb_ms  = bkp_read(FLT_BKP_HB_MS);
    last_record.tick   = bkp_read(FLT_BKP_TICK);
    last_valid = (last_record.kind != APP_FAULT_NONE) ? 1 : 0;
  }
}

static void fault_store(const app_fault_record_t *rec)
{
  HAL_PWR_EnableBkUpAccess();

  RTC->BKP1R = 0U;               /* invalidate while rewriting */
  __DMB();
  bkp_write(FLT_BKP_KIND, rec->kind);
  bkp_write(FLT_BKP_PC, rec->pc);
  bkp_write(FLT_BKP_LR, rec->lr);
  bkp_write(FLT_BKP_XPSR, rec->xpsr);
  bkp_write(FLT_BKP_CFSR, rec->cfsr);
  bkp_write(FLT_BKP_HFSR, rec->hfsr);
  bkp_write(FLT_BKP_MMFAR, rec->mmfar);
  bkp_write(FLT_BKP_BFAR, rec->bfar);
  bkp_write(FLT_BKP_R0, rec->r0);
  bkp_write(FLT_BKP_R1, rec->r1);
  bkp_write(FLT_BKP_R2, rec->r2);
  bkp_write(FLT_BKP_R3, rec->r3);
  bkp_write(FLT_BKP_R12, rec->r12);
  bkp_write(FLT_BKP_SP, rec->sp);
  bkp_write(FLT_BKP_HB_ID, rec->hb_id);
  bkp_write(FLT_BKP_HB_MS, rec->hb_ms);
  bkp_write(FLT_BKP_TICK, rec->tick);
  __DMB();
  RTC->BKP1R = APP_FAULT_MAGIC;
  __DMB();

  last_record = *rec;
  last_valid = 1;
}

void app_fault_record_hardfault(const uint32_t *sp)
{
  app_fault_record_t rec;

  memset(&rec, 0, sizeof(rec));
  rec.kind  = APP_FAULT_HARDFAULT;
  rec.r0    = sp[0];
  rec.r1    = sp[1];
  rec.r2    = sp[2];
  rec.r3    = sp[3];
  rec.r12   = sp[4];
  rec.lr    = sp[5];
  rec.pc    = sp[6];
  rec.xpsr  = sp[7];
  rec.sp    = (uint32_t)(uintptr_t)sp;
  rec.cfsr  = SCB->CFSR;
  rec.hfsr  = SCB->HFSR;
  rec.mmfar = SCB->MMFAR;
  rec.bfar  = SCB->BFAR;
  rec.tick  = HAL_GetTick();
  fault_store(&rec);
}

void app_fault_record_watchdog(uint32_t hb_id, uint32_t stall_ms)
{
  app_fault_record_t rec;

  memset(&rec, 0, sizeof(rec));
  rec.kind  = APP_FAULT_WATCHDOG;
  rec.hb_id = hb_id;
  rec.hb_ms = stall_ms;
  rec.tick  = HAL_GetTick();
  fault_store(&rec);
}

void app_fault_record_stack(uint32_t hb_id, uint32_t first_byte)
{
  app_fault_record_t rec;

  memset(&rec, 0, sizeof(rec));
  rec.kind  = APP_FAULT_STACK;
  rec.hb_id = hb_id;
  rec.hb_ms = first_byte;
  rec.tick  = HAL_GetTick();
  fault_store(&rec);
}

void app_fault_clear(void)
{
  HAL_PWR_EnableBkUpAccess();

  RTC->BKP1R = 0U;
  __DMB();
  for (uint32_t i = 2U; i <= 18U; i++)
  {
    bkp_write(i, 0U);
  }
  memset(&last_record, 0, sizeof(last_record));
  last_valid = 0;
}

const app_fault_record_t *app_fault_last(void)
{
  return (last_valid != 0) ? &last_record : NULL;
}

int app_fault_valid(void)
{
  return last_valid;
}

uint32_t app_fault_reset_flags(void)
{
  return reset_flags;
}

/* Local copies of the heartbeat and stack names (matching app_config.h and
   app_stacks.h); referencing app_watchdog/app_stacks from the HardFault path
   is unnecessary and these tables are tiny. */
static const char *hb_name(uint32_t id)
{
  static const char *const names[] = {
      "monitor", "console", "sampler", "telem", "storage",
      "net", "echo", "tcp", "worker", "led"};

  if (id < (sizeof(names) / sizeof(names[0])))
  {
    return names[id];
  }
  return "?";
}

static const char *stack_name(uint32_t id)
{
  static const char *const names[] = {
      "console", "monitor", "net", "echo", "led",
      "worker", "sampler", "telem", "storage", "tcp"};

  if (id < (sizeof(names) / sizeof(names[0])))
  {
    return names[id];
  }
  return "?";
}

int app_fault_format(char *buf, uint32_t max)
{
  const app_fault_record_t *r = app_fault_last();
  int n;

  if ((buf == NULL) || (max == 0U))
  {
    return 0;
  }
  if (r == NULL)
  {
    n = snprintf(buf, max, "no fault record");
  }
  else if (r->kind == APP_FAULT_WATCHDOG)
  {
    n = snprintf(buf, max,
                 "kind=watchdog hb=%s no-heartbeat=%lums tick=%lums",
                 hb_name(r->hb_id), (unsigned long)r->hb_ms,
                 (unsigned long)r->tick);
  }
  else if (r->kind == APP_FAULT_STACK)
  {
    n = snprintf(buf, max,
                 "kind=stack name=%s first=0x%02lx tick=%lums",
                 stack_name(r->hb_id), (unsigned long)(r->hb_ms & 0xFFU),
                 (unsigned long)r->tick);
  }
  else if (r->kind == APP_FAULT_HARDFAULT)
  {
    n = snprintf(buf, max,
                 "kind=hardfault pc=%08lx lr=%08lx xpsr=%08lx sp=%08lx "
                 "cfsr=%08lx hfsr=%08lx mmfar=%08lx bfar=%08lx "
                 "r0=%08lx r1=%08lx r2=%08lx r3=%08lx r12=%08lx tick=%lums",
                 (unsigned long)r->pc, (unsigned long)r->lr,
                 (unsigned long)r->xpsr, (unsigned long)r->sp,
                 (unsigned long)r->cfsr, (unsigned long)r->hfsr,
                 (unsigned long)r->mmfar, (unsigned long)r->bfar,
                 (unsigned long)r->r0, (unsigned long)r->r1,
                 (unsigned long)r->r2, (unsigned long)r->r3,
                 (unsigned long)r->r12, (unsigned long)r->tick);
  }
  else
  {
    n = snprintf(buf, max, "kind=%lu tick=%lums",
                 (unsigned long)r->kind, (unsigned long)r->tick);
  }

  if (n < 0)
  {
    return 0;
  }
  return (n >= (int)max) ? (int)max - 1 : n;
}

void app_fault_report(void)
{
  char detail[320];
  const app_fault_record_t *r = app_fault_last();
  uint32_t rsr = reset_flags;

  con_printf("reset: rsr=0x%08lx iwdg=%lu pin=%lu por=%lu sft=%lu bor=%lu\r\n",
             (unsigned long)rsr,
             (unsigned long)((rsr & RCC_RSR_IWDG1RSTF) ? 1U : 0U),
             (unsigned long)((rsr & RCC_RSR_PINRSTF) ? 1U : 0U),
             (unsigned long)((rsr & RCC_RSR_PORRSTF) ? 1U : 0U),
             (unsigned long)((rsr & RCC_RSR_SFTRSTF) ? 1U : 0U),
             (unsigned long)((rsr & RCC_RSR_BORRSTF) ? 1U : 0U));

  if (r == NULL)
  {
    con_printf("fault: none\r\n");
  }
  else if (r->kind == APP_FAULT_HARDFAULT)
  {
    con_printf("fault: hardfault pc=%08lx lr=%08lx xpsr=%08lx sp=%08lx\r\n",
               (unsigned long)r->pc, (unsigned long)r->lr,
               (unsigned long)r->xpsr, (unsigned long)r->sp);
    con_printf("fault: cfsr=%08lx hfsr=%08lx mmfar=%08lx bfar=%08lx tick=%lums\r\n",
               (unsigned long)r->cfsr, (unsigned long)r->hfsr,
               (unsigned long)r->mmfar, (unsigned long)r->bfar,
               (unsigned long)r->tick);
    con_printf("fault: r0=%08lx r1=%08lx r2=%08lx r3=%08lx r12=%08lx\r\n",
               (unsigned long)r->r0, (unsigned long)r->r1,
               (unsigned long)r->r2, (unsigned long)r->r3,
               (unsigned long)r->r12);
  }
  else
  {
    (void)app_fault_format(detail, sizeof(detail));
    con_printf("fault: %s\r\n", detail);
  }
}

int app_fault_log_to_sd(void)
{
  char stamp[24];
  char detail[320];
  char line[384];
  int n;

  if ((last_valid == 0) || (app_fxsd_is_mounted() == 0))
  {
    return 0;
  }

  app_rtc_format(stamp, sizeof(stamp));
  (void)app_fault_format(detail, sizeof(detail));
  n = snprintf(line, sizeof(line), "%s rsr=0x%08lx %s\r\n", stamp,
               (unsigned long)reset_flags, detail);
  if (n <= 0)
  {
    return 0;
  }

  if (app_fxsd_lock_timeout(APP_MS_TO_TICKS(500U)) != 0)
  {
    return -1;
  }
  int rc = app_fxsd_write_file("FAULT.LOG", line, 1);
  (void)app_fxsd_unlock();

  if (rc == 0)
  {
    /* The RAM copy stays visible to this boot's `fault` command; only the
       backup-domain copy is disarmed so the next boot does not log it again. */
    HAL_PWR_EnableBkUpAccess();
    RTC->BKP1R = 0U;
    __DMB();
  }
  return (rc == 0) ? 0 : -1;
}
