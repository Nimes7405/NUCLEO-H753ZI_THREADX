#ifndef APP_AUTOLOG_H
#define APP_AUTOLOG_H

#include <stdint.h>

/*
 * Host-free one-hour logger: a short press on USER (B1) starts a continuous
 * capture to the microSD card, a second press stops it early, and the
 * APP_AUTOLOG_DURATION_MS timer stops it automatically.
 *
 * The state machine and the LD1 LED pattern live in the monitor thread.
 *   IDLE    LD1 slow blink (1 Hz)   waiting for a press
 *   RUNNING LD1 fast blink (5 Hz)   capturing
 *   DONE    LD1 steady on           finished / stopped, next press starts again
 */
typedef enum
{
  APP_AUTOLOG_IDLE = 0,
  APP_AUTOLOG_RUNNING,
  APP_AUTOLOG_DONE
} app_autolog_state_t;

/* Called by the console thread once the boot mounts (RAM disk + SD) are done. */
void app_autolog_set_ready(void);

/* Called from the monitor thread every APP_MONITOR_PERIOD_MS. */
void app_autolog_poll(void);

app_autolog_state_t app_autolog_state(void);
uint32_t app_autolog_remaining_s(void);
void app_autolog_report(void);

/* Console equivalents of the USER key, for debugging / scripted tests. */
int app_autolog_start(void);
void app_autolog_stop(void);
/* Queue a press to be handled by the monitor thread (same path as the key). */
void app_autolog_sim_press(void);

#endif
