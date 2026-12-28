#ifndef APP_MSC_H
#define APP_MSC_H

#include "ux_api.h"
#include "ux_device_class_storage.h"

/* USB mass storage class exporting the SPI microSD card as one read-only LUN.
   Read-only is deliberate: the logger keeps writing through FileX, so letting
   the host write as well would have both sides caching FAT sectors. Block level
   access is serialised by the mutex inside app_sdspi. */

void app_msc_params_init(UX_SLAVE_CLASS_STORAGE_PARAMETER *param);
void app_msc_report(void);

/* Flip the LUN's read-only flag. A host reads it from MODE SENSE at
   enumeration, which is why app_media re-enumerates after a transition. */
void app_msc_set_writable(int on);
void app_msc_report_write_path(void);

#endif
