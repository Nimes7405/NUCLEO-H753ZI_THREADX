/**
  ******************************************************************************
  * @file    Core/Src/app_media.c
  * @brief   Ownership of the microSD card: FileX or the USB host, never both.
  *
  *   Reads are safe to overlap because app_sdspi serialises block transfers and
  *   read-only access cannot move FAT sectors. Writes are not: two FAT caches
  *   on one volume lose entries in a way that surfaces minutes later. So the
  *   card has an explicit owner, and handing it over is a state transition that
  *   empties the firmware side first (stop capture, close the log, unmount).
  ******************************************************************************
  */

#include "app_media.h"
#include "app_acq.h"
#include "app_fxsd.h"
#include "app_log.h"
#include "app_msc.h"
#include "app_sdspi.h"
#include "app_usb.h"
#include "tx_api.h"

static TX_MUTEX media_mutex;
static uint8_t media_mutex_ready;

static volatile app_media_owner_t owner = APP_MEDIA_FW;
static volatile uint32_t pending_reclaim;

/* Re-enumerating on purpose (to refresh MODE SENSE) also disconnects the host,
   which looks exactly like an unplug to the deactivate callback. Without this
   window the auto-reclaim stole the card back microseconds after a handover. */
static volatile uint32_t suppress_detach_until;
#define MEDIA_SUPPRESS_MS   8000U

/* A detach only means "the user unplugged" once this boot has seen the host
   finish enumerating. Without it, the bus resets the host performs while
   re-enumerating (which can take seconds) are mistaken for an unplug. */
static volatile uint32_t host_enumerated;

static void media_begin_reenumerate(void)
{
  pending_reclaim = 0U;
  host_enumerated = 0U;
  suppress_detach_until = HAL_GetTick() + MEDIA_SUPPRESS_MS;
}

void app_media_notify_host_enumerated(void)
{
  host_enumerated = 1U;
  app_log_printf("media: host enumerated t=%lu\r\n", (unsigned long)HAL_GetTick());
}

static uint32_t transitions;
static uint32_t handover_refused;
static int last_rc;

static int media_lock(void)
{
  if (media_mutex_ready == 0U)
  {
    return 0;
  }
  return (tx_mutex_get(&media_mutex, TX_WAIT_FOREVER) == TX_SUCCESS) ? 0 : -1;
}

static void media_unlock(void)
{
  if (media_mutex_ready != 0U)
  {
    (void)tx_mutex_put(&media_mutex);
  }
}

void app_media_system_init(void)
{
  if (tx_mutex_create(&media_mutex, "media", TX_INHERIT) == TX_SUCCESS)
  {
    media_mutex_ready = 1U;
  }
}

app_media_owner_t app_media_owner(void)
{
  return owner;
}

int app_media_owner_is_host(void)
{
  return (owner == APP_MEDIA_HOST) ? 1 : 0;
}

int app_media_handover(void)
{
  int rc;

  if (owner == APP_MEDIA_HOST)
  {
    return 0;
  }
  if (media_lock() != 0)
  {
    return -1;
  }

  if (app_acq_running() != 0)
  {
    app_log_printf("media: stopping capture for the handover\r\n");
    app_acq_stop();
  }

  /* This also switches the writer to the RAM disk, so a capture started by
     mistake cannot append into a volume FileX no longer owns. */
  rc = app_acq_set_target(0);
  if (rc != 0)
  {
    app_log_printf("media: RAM disk unavailable rc=%d, keeping the card\r\n", rc);
    handover_refused++;
    last_rc = -2;
    media_unlock();
    return -2;
  }

  if (app_sdspi_ready() == 0U)
  {
    app_log_printf("media: no card to hand over\r\n");
    handover_refused++;
    last_rc = -3;
    media_unlock();
    return -3;
  }

  (void)app_fxsd_lock();
  rc = app_fxsd_unmount();
  (void)app_fxsd_unlock();
  if (rc != 0)
  {
    app_log_printf("media: fx_media_close rc=%d\r\n", rc);
    handover_refused++;
    last_rc = -4;
    media_unlock();
    return -4;
  }

  app_msc_set_writable(1);
  owner = APP_MEDIA_HOST;
  host_enumerated = 0U;
  transitions++;
  pending_reclaim = 0U;
  last_rc = 0;
  app_log_printf("media: card handed to the host (FileX unmounted, LUN writable)\r\n");
  app_log_printf("media: eject/sync on the host before unplugging; 'media fw' takes it back\r\n");
  media_unlock();

  /* The host read MODE SENSE while the LUN was still read-only, so it has to
     see the device again before it will mount the volume read-write. */
  if (app_usb_connected() != 0)
  {
    app_log_printf("media: re-enumerating so the host re-reads the write-protect bit\r\n");
    media_begin_reenumerate();
    app_usb_reconnect();
  }
  return 0;
}

int app_media_reclaim(int force)
{
  int rc;

  if (owner == APP_MEDIA_FW)
  {
    return 0;
  }
  if (media_lock() != 0)
  {
    return -1;
  }

  if ((app_usb_connected() != 0) && (force == 0))
  {
    app_log_printf("media: host is still attached; eject it first, or 'media fw force'\r\n");
    last_rc = -2;
    media_unlock();
    return -2;
  }

  if (app_sdspi_ready() == 0U)
  {
    app_log_printf("media: no card, staying in host mode\r\n");
    last_rc = -3;
    media_unlock();
    return -3;
  }

  /* Read-only first: if the mount below fails the host must not find a LUN it
     is still allowed to write while FileX is missing. */
  app_msc_set_writable(0);

  rc = app_fxsd_mount();
  if (rc != 0)
  {
    app_log_printf("media: mount rc=%d, staying in host mode\r\n", rc);
    last_rc = -4;
    media_unlock();
    return -4;
  }

  rc = app_acq_set_target(1);
  if (rc != 0)
  {
    app_log_printf("media: mount ok but target switch rc=%d\r\n", rc);
  }

  owner = APP_MEDIA_FW;
  host_enumerated = 0U;
  transitions++;
  pending_reclaim = 0U;
  last_rc = 0;
  app_log_printf("media: card back with FileX, LUN read-only\r\n");
  media_unlock();

  if ((force != 0) && (app_usb_connected() != 0))
  {
    media_begin_reenumerate();
    app_usb_reconnect();
  }
  return 0;
}

void app_media_notify_host_detached(void)
{
  if (HAL_GetTick() < suppress_detach_until)
  {
    app_log_printf("media: detach t=%lu ignored (own re-enumeration)\r\n",
                   (unsigned long)HAL_GetTick());
    return;
  }
  if (owner != APP_MEDIA_HOST)
  {
    /* Nothing to reclaim: the firmware already owns the card. Recording this
       anyway left `media` reporting pending=1 forever. */
    return;
  }
  app_log_printf("media: detach t=%lu -> pending reclaim\r\n",
                 (unsigned long)HAL_GetTick());
  pending_reclaim = 1U;
}

void app_media_service(void)
{
  /* Only once the host is really gone: the deactivate callback also fires on a
     bus reset during enumeration, which must not steal the card back. */
  if ((pending_reclaim != 0U) && (owner == APP_MEDIA_HOST) &&
      (host_enumerated != 0U) && (app_usb_connected() == 0) &&
      (HAL_GetTick() >= suppress_detach_until))
  {
    pending_reclaim = 0U;
    app_log_printf("media: auto-reclaim t=%lu\r\n", (unsigned long)HAL_GetTick());
    (void)app_media_reclaim(1);
  }
}

void app_media_report(void)
{
  app_log_printf("media owner=%s transitions=%lu pending=%lu enumerated=%lu last_rc=%d\r\n",
                 (owner == APP_MEDIA_HOST) ? "host" : "firmware",
                 (unsigned long)transitions,
                 (unsigned long)pending_reclaim,
                 (unsigned long)host_enumerated, last_rc);
  app_log_printf("media filex=%s card=%lu blocks handover_refused=%lu\r\n",
                 (app_fxsd_mounted_ready() == 0) ? "mounted" : "unmounted",
                 (unsigned long)app_sdspi_blocks(),
                 (unsigned long)handover_refused);
  app_msc_report_write_path();
}
