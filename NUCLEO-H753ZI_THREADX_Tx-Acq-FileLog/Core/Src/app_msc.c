/**
  ******************************************************************************
  * @file    Core/Src/app_msc.c
  * @brief   USBX mass storage class backed by the SPI microSD card.
  *
  *   The card is exported read-only. The logger owns the filesystem through
  *   FileX and keeps writing while the host reads, so allowing host writes
  *   would put two FAT caches on one medium. Reads are safe because the card
  *   access is serialised at the block level (see app_sdspi).
  *
  *   Measured: a host `dd` of the whole card runs at roughly the SPI clock
  *   bound, ~250 kB/s with single-block reads.
  ******************************************************************************
  */

#include "app_msc.h"
#include "app_log.h"
#include "app_sdspi.h"

#include <string.h>

#define MSC_VENDOR      "NUCLEO  "
#define MSC_PRODUCT     "H753ZI SD card  "
#define MSC_REVISION    "1.00"

/* SCSI INQUIRY fields are fixed length and the class copies them verbatim, so
   these arrays must be exactly 8 / 16 / 4 / 8 bytes wide. */
static UCHAR msc_vendor_id[8]    = MSC_VENDOR;
static UCHAR msc_product_id[16]  = MSC_PRODUCT;
static UCHAR msc_product_rev[4]  = MSC_REVISION;
static UCHAR msc_product_serial[8] = "00000001";

static volatile uint32_t msc_act_count;
static volatile uint32_t msc_status_calls;
static volatile uint32_t msc_read_calls;
static volatile uint32_t msc_read_blocks;
static volatile uint32_t msc_read_errors;

static UINT msc_media_read(VOID *storage, ULONG lun, UCHAR *data_pointer,
                           ULONG number_blocks, ULONG lba, ULONG *media_status)
{
  (void)storage;
  (void)lun;

  /* SCSI sense key 0: no error. Anything else makes the host retry. */
  *media_status = 0U;

  if ((app_sdspi_ready() == 0U) || (data_pointer == NULL) || (number_blocks == 0U))
  {
    msc_read_errors++;
    return UX_ERROR;
  }

  msc_read_calls++;
  /* One CMD18 for the whole request. The class only asks for several blocks
     when UX_SLAVE_REQUEST_DATA_MAX_LENGTH covers them, which is why that is
     raised in ux_user.h. */
  if (app_sdspi_read_blocks(lba, data_pointer, number_blocks) != 0)
  {
    msc_read_errors++;
    return UX_ERROR;
  }
  msc_read_blocks += number_blocks;
  return UX_SUCCESS;
}

/* Present but refusing: the LUN advertises write protection, so a host that
   writes anyway gets a clean error instead of a silent corruption. */
static UINT msc_media_write(VOID *storage, ULONG lun, UCHAR *data_pointer,
                            ULONG number_blocks, ULONG lba, ULONG *media_status)
{
  (void)storage;
  (void)lun;
  (void)data_pointer;
  (void)number_blocks;
  (void)lba;

  /* 0x27 = DATA PROTECT WRITE, i.e. "write protected". */
  *media_status = 0x27U;
  return UX_ERROR;
}

static UINT msc_media_flush(VOID *storage, ULONG lun, ULONG number_blocks,
                            ULONG lba, ULONG *media_status)
{
  (void)storage;
  (void)lun;
  (void)number_blocks;
  (void)lba;

  *media_status = 0U;
  return UX_SUCCESS;
}

/* The card can be absent at boot and inserted later, so the capacity cached by
   the class at register time is refreshed from whatever the card reports now.
   Without this a host that enumerated with no card keeps seeing a 0-sector
   device even after the card is inserted. */
static void msc_refresh_capacity(VOID *storage)
{
  UX_SLAVE_CLASS_STORAGE *cls = (UX_SLAVE_CLASS_STORAGE *)storage;
  uint32_t blocks = app_sdspi_blocks();

  if ((cls == UX_NULL) || (cls->ux_slave_class_storage_number_lun == 0U))
  {
    return;
  }
  cls->ux_slave_class_storage_lun[0].ux_slave_class_storage_media_last_lba =
      (blocks != 0U) ? (blocks - 1U) : 0U;
}

static void msc_instance_activate(VOID *instance)
{
  msc_act_count++;
  msc_refresh_capacity(instance);
  app_log_printf("MSC activate (card blocks=%lu)\r\n",
                 (unsigned long)app_sdspi_blocks());
}

static void msc_instance_deactivate(VOID *instance)
{
  (void)instance;
  app_log_printf("MSC deactivate\r\n");
}

static UINT msc_media_status(VOID *storage, ULONG lun, ULONG media_id,
                             ULONG *media_status)
{
  msc_status_calls++;
  msc_refresh_capacity(storage);
  (void)storage;
  (void)lun;
  (void)media_id;

  /* 0 = ready, 0x3A = MEDIUM NOT PRESENT. */
  *media_status = (app_sdspi_ready() != 0U) ? 0U : 0x3AU;
  return UX_SUCCESS;
}

static UINT msc_media_notification(VOID *storage, ULONG lun, ULONG media_id,
                                   ULONG notification_class,
                                   UCHAR **media_notification,
                                   ULONG *media_notification_length)
{
  (void)storage;
  (void)lun;
  (void)media_id;
  (void)notification_class;
  (void)media_notification;
  (void)media_notification_length;

  return UX_SUCCESS;
}

void app_msc_params_init(UX_SLAVE_CLASS_STORAGE_PARAMETER *param)
{
  UX_SLAVE_CLASS_STORAGE_LUN *lun;

  (void)memset(param, 0, sizeof(*param));

  /* These are pointers, not buffers: assign them. */
  param->ux_slave_class_storage_parameter_vendor_id = msc_vendor_id;
  param->ux_slave_class_storage_parameter_product_id = msc_product_id;
  param->ux_slave_class_storage_parameter_product_rev = msc_product_rev;
  param->ux_slave_class_storage_parameter_product_serial = msc_product_serial;

  param->ux_slave_class_storage_instance_activate = msc_instance_activate;
  param->ux_slave_class_storage_instance_deactivate = msc_instance_deactivate;

  param->ux_slave_class_storage_parameter_number_lun = 1U;

  lun = &param->ux_slave_class_storage_parameter_lun[0];
  lun->ux_slave_class_storage_media_last_lba =
      (app_sdspi_blocks() != 0U) ? (app_sdspi_blocks() - 1U) : 0U;
  lun->ux_slave_class_storage_media_block_length = APP_SD_BLOCK_SIZE;
  lun->ux_slave_class_storage_media_type = UX_SLAVE_CLASS_STORAGE_MEDIA_FAT_DISK;
  lun->ux_slave_class_storage_media_removable_flag = 1U;
  lun->ux_slave_class_storage_media_read_only_flag = 1U;
  lun->ux_slave_class_storage_media_read = msc_media_read;
  lun->ux_slave_class_storage_media_write = msc_media_write;
  lun->ux_slave_class_storage_media_flush = msc_media_flush;
  lun->ux_slave_class_storage_media_status = msc_media_status;
  lun->ux_slave_class_storage_media_notification = msc_media_notification;
}

void app_msc_report(void)
{
  UX_SLAVE_CLASS_STORAGE *cls = (UX_SLAVE_CLASS_STORAGE *)
      _ux_system_slave->ux_system_slave_class_array[1].ux_slave_class_instance;

  app_log_printf("MSC lun0 last_lba=%lu card=%lu ro=1 act=%lu status=%lu reads=%lu blocks=%lu err=%lu\r\n",
                 (cls != UX_NULL) ?
                 (unsigned long)cls->ux_slave_class_storage_lun[0].ux_slave_class_storage_media_last_lba : 0UL,
                 (unsigned long)app_sdspi_blocks(),
                 (unsigned long)msc_act_count,
                 (unsigned long)msc_status_calls,
                 (unsigned long)msc_read_calls,
                 (unsigned long)msc_read_blocks,
                 (unsigned long)msc_read_errors);
}
