#ifndef APP_LOG_H
#define APP_LOG_H

#include <stdint.h>

void app_log_init(void);          /* UART only, safe before the scheduler */
void app_log_thread_init(void);   /* ThreadX objects, from tx_application_define */
void app_log_set_ready(void);
void app_log_write(const char *data, uint32_t len);
void app_log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Non-blocking line reader: returns 1 and fills `out` when a full line has
   been received on the console. */
int app_log_get_line(char *out, uint32_t max);

#endif
