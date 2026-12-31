#ifndef APP_FAULT_H
#define APP_FAULT_H

#include <stdint.h>

/*
 * Reset cause and fault records.
 *
 * The last reset reason is captured from RCC->RSR on boot (then cleared, so
 * the next boot reports only its own cause). A fault record is written to the
 * RTC backup registers, which survive a reset or an IWDG reset as long as the
 * backup domain has power, and is appended to FAULT.LOG on the card once the
 * volume is mounted. Hardware faults are recorded from the HardFault handler
 * with no locks or allocations; that handler then stops feeding the IWDG so
 * the watchdog completes the reset.
 */

typedef enum
{
  APP_FAULT_NONE = 0,
  APP_FAULT_HARDFAULT = 1,
  APP_FAULT_WATCHDOG = 2,
  APP_FAULT_STACK = 3
} app_fault_kind_t;

typedef struct
{
  uint32_t kind;
  uint32_t pc;
  uint32_t lr;
  uint32_t xpsr;
  uint32_t cfsr;
  uint32_t hfsr;
  uint32_t mmfar;
  uint32_t bfar;
  uint32_t r0;
  uint32_t r1;
  uint32_t r2;
  uint32_t r3;
  uint32_t r12;
  uint32_t sp;
  uint32_t hb_id;       /* watchdog/stack: heartbeat or stack id */
  uint32_t hb_ms;       /* watchdog: no-heartbeat time; stack: first byte */
  uint32_t tick;        /* HAL tick (ms) at the fault */
} app_fault_record_t;

/* Capture RCC->RSR and read the backup-domain record; call early in main(). */
void app_fault_init(void);

const app_fault_record_t *app_fault_last(void);
int app_fault_valid(void);
uint32_t app_fault_reset_flags(void);
void app_fault_clear(void);
void app_fault_report(void);

/* Human-readable cause line (without timestamp/newline); returns length. */
int app_fault_format(char *buf, uint32_t max);

/* Append the last record to FAULT.LOG on the mounted card and disarm the
   backup copy.  0 when written or when there was nothing to write. */
int app_fault_log_to_sd(void);

/* Fault capture, safe from interrupt/handler context. */
void app_fault_record_hardfault(const uint32_t *sp);
void app_fault_record_watchdog(uint32_t hb_id, uint32_t stall_ms);
void app_fault_record_stack(uint32_t hb_id, uint32_t first_byte);

#endif
