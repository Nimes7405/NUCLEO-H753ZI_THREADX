#ifndef APP_NVM_H
#define APP_NVM_H

#include <stdint.h>

/*
 * Parameter storage in the last two sectors of Flash bank 2 (128 KB each).
 *
 * Each save appends one 32-byte record (256-bit Flash word) with a monotonic
 * sequence number and a CRC32; boot scans both sectors and picks the newest
 * valid record. When the active sector fills up, the other sector is erased
 * and the new record is written there first, so a power loss can never leave
 * the board without a valid copy.
 */

#define APP_NVM_FLAG_BUF_ENABLE   0x00000001UL
/* Start acquisition + telemetry automatically after boot (set by `telem auto`). */
#define APP_NVM_FLAG_AUTOSTART    0x00000002UL
#define APP_NVM_FLAG_VALID_MASK   (APP_NVM_FLAG_BUF_ENABLE | APP_NVM_FLAG_AUTOSTART)

typedef struct
{
  uint32_t dest_ip;
  uint32_t dest_port;
  uint32_t flags;
} app_nvm_params_t;

/* Read both sectors and select the newest valid record (or the defaults). */
void app_nvm_init(void);

/* Copy of the current parameters (defaults when nothing was ever saved). */
void app_nvm_current(app_nvm_params_t *out);

/* 0 when a saved record was loaded, -1 when the defaults are in effect. */
int app_nvm_valid(void);

/* Append a new record.  0 on success. */
int app_nvm_save(const app_nvm_params_t *params);

/* Erase both parameter sectors and return to the defaults. */
int app_nvm_erase(void);

void app_nvm_report(void);

uint32_t app_nvm_active_sector(void);
uint32_t app_nvm_seq(void);
uint32_t app_nvm_writes(void);
uint32_t app_nvm_erases(void);
extern volatile uint32_t nvm_last_status;

#endif
