#ifndef APP_STACKS_H
#define APP_STACKS_H

#include <stdint.h>

/*
 * Thread stack high-water tracking.
 *
 * Each stack is filled with a known byte right before tx_thread_create() and
 * the console reports how many bytes from the base have been touched since.
 * ThreadX's own high-water pointer is only maintained with stack checking
 * enabled, so this stays independent of that option.
 */

typedef enum
{
  APP_STK_CONSOLE = 0,
  APP_STK_MONITOR,
  APP_STK_NET,
  APP_STK_ECHO,
  APP_STK_LED,
  APP_STK_WORKER,
  APP_STK_SAMPLER,
  APP_STK_TELEM,
  APP_STK_STORAGE,
  APP_STK_TCP,
  APP_STK_COUNT
} app_stack_id_t;

void app_stacks_bind(app_stack_id_t id, void *base, uint32_t size);
uint32_t app_stacks_used(app_stack_id_t id);
uint32_t app_stacks_size(app_stack_id_t id);
int app_stacks_any_overflow(void);
int app_stacks_overflow_id(void);
uint8_t app_stacks_first_byte(app_stack_id_t id);
const char *app_stacks_name(app_stack_id_t id);
void app_stacks_report(void);

#endif
