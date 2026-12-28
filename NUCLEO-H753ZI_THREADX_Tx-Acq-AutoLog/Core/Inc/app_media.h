#ifndef APP_MEDIA_H
#define APP_MEDIA_H

#include <stdint.h>

/*
 * Who owns the microSD card right now.
 *
 *   APP_MEDIA_FW    FileX owns it: the logger appends CSV, and the USB host may
 *                   read it (block transfers are serialised) but not write.
 *   APP_MEDIA_HOST  FileX is unmounted and the card belongs to the USB host,
 *                   read and write. Nothing on the board touches it.
 *
 * Exactly one FAT writer at a time is the whole point. FileX and a host both
 * cache FAT and directory sectors, so letting them write concurrently corrupts
 * the volume in a way that only shows up minutes later, on the host.
 */

typedef enum
{
  APP_MEDIA_FW = 0,
  APP_MEDIA_HOST
} app_media_owner_t;

void app_media_system_init(void);            /* ThreadX objects, pre-scheduler */

app_media_owner_t app_media_owner(void);
int app_media_owner_is_host(void);           /* 1 when the host owns the card */

/* Stops capture, closes the log, unmounts FileX, then makes the LUN writable.
   0 on success, negative when the handover was refused (nothing changed). */
int app_media_handover(void);

/* Mounts FileX again and makes the LUN read-only. `force` permits it while the
   USB link is still up; only the caller that knows the host flushed should. */
int app_media_reclaim(int force);

/* From the MSC deactivate callback: schedules a reclaim for when the host has
   really gone, so an unplug alone gives the card back to the firmware. */
/* From the MSC activate callback: the host finished enumerating, so a later
   detach really is an unplug and not one of the resets enumeration causes. */
void app_media_notify_host_enumerated(void);
void app_media_notify_host_detached(void);

/* Deferred work (mount calls block), called from the monitor thread. */
void app_media_service(void);

void app_media_report(void);

#endif
