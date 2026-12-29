#ifndef APP_CMD_H
#define APP_CMD_H

#include <stdint.h>

/* Line-oriented console command interpreter; creates its own thread, so call
   from tx_application_define(). */
void app_cmd_thread_init(void);

/* Command lines handled since boot. */
extern volatile uint32_t cmd_count;

#endif
