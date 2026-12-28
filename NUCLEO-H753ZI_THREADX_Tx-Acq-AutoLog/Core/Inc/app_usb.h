#ifndef APP_USB_H
#define APP_USB_H

#include <stdint.h>
#include "main.h"
#include "tx_api.h"

/* CDC-ACM device on OTG_FS (CN13, PA11/PA12): gives the host a virtual serial
   port. The console keeps working over USART3, so a dead USB link never costs
   the debug channel. */

extern PCD_HandleTypeDef hpcd_USB_FS;
extern volatile uint32_t app_usb_irq_count;
extern volatile uint32_t app_usb_irq_sts_seen;
extern volatile uint32_t app_usb_ev_reset;
extern volatile uint32_t app_usb_ev_enumdne;
extern volatile uint32_t app_usb_ev_rxflvl;

void app_usb_system_init(void);          /* ThreadX objects, before the scheduler */
void app_usb_rx_thread_entry(ULONG thread_input);
void app_usb_tx_thread_entry(ULONG thread_input);

/* Pull bytes received from the host. Returns 0 when nothing is pending. */
uint32_t app_usb_read(uint8_t *buffer, uint32_t max);

/* Queue bytes for the host. Best effort: drops when the ring is full or the
   host has not configured the device, because log output must never block. */
void app_usb_write(const char *data, uint32_t len);

/* Wait for the queued bytes to reach the host. Used where ordering matters. */
int app_usb_flush(uint32_t timeout_ticks);

/* Send a block synchronously. Returns 0 on success. */
int app_usb_send_blocking(const uint8_t *data, uint32_t len);

/* Suppress the async mirror while a block transfer owns the pipe. */
void app_usb_set_dump(int on);

int app_usb_connected(void);
int app_usb_ready(void);
void app_usb_report(void);
/* Raw controller and pad state; distinguishes "no VBUS / no cable" from
   "cable present but the host never issued a bus reset". */
void app_usb_report_regs(void);
/* Toggle the D+ pull-up and log the pad level in both states. */
void app_usb_pullup_test(void);
/* Drop the pull-up for 200 ms so the host enumerates from scratch. */
void app_usb_reconnect(void);

#endif
