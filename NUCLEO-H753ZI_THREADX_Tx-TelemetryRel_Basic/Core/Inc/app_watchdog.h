#ifndef APP_WATCHDOG_H
#define APP_WATCHDOG_H

#include "app_config.h"

void app_watchdog_init(void);
int app_watchdog_poll(void);
uint32_t app_watchdog_feed_count(void);
/* Refresh the IWDG around a known-long operation, without marking another
   thread's heartbeat. Never call this from the threads being supervised. */
void app_watchdog_kick(void);

void app_hb_mark(app_hb_id_t id);
uint32_t app_hb_get(app_hb_id_t id);
const char *app_hb_name(app_hb_id_t id);
void app_hb_set_stall(app_hb_id_t id, int on);

#endif
