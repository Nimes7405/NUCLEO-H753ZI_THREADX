/**
  ******************************************************************************
  * @file    Core/Src/app_usb.c
  * @brief   USBX CDC-ACM virtual COM port on the OTG_FS controller.
  *
  *   The whole device framework is one buffer: the device descriptor followed
  *   by a single configuration with a CDC-ACM function. No Interface
  *   Association Descriptor is needed because the device descriptor already
  *   declares class 0x02 (CDC).
  *
  *   interface 0  CDC communication + interrupt IN 0x81 (line coding requests)
  *   interface 1  CDC data          + bulk OUT 0x02 / bulk IN 0x83
  *
  *   VID/PID are ST's virtual COM port pair (0x0483/0x5740) so every desktop
  *   OS already ships a driver for it.
  ******************************************************************************
  */

#include "app_usb.h"
#include "app_config.h"
#include "app_log.h"
#include "app_msc.h"
#include "app_stacks.h"
#include "app_watchdog.h"

#include "ux_api.h"
#include "ux_system.h"
#include "ux_device_class_cdc_acm.h"
#include "ux_dcd_stm32.h"
#include "stm32h7xx_ll_crs.h"

#include <stdio.h>
#include <string.h>

/* The device-side registers are a separate CMSIS view at base + 0x800. */
#define USB_DEV ((USB_OTG_DeviceTypeDef *)(USB_OTG_FS_PERIPH_BASE + USB_OTG_DEVICE_BASE))

PCD_HandleTypeDef hpcd_USB_FS;
volatile uint32_t app_usb_irq_count;
volatile uint32_t app_usb_irq_sts_seen;
volatile uint32_t app_usb_ev_reset;
volatile uint32_t app_usb_ev_enumdne;
volatile uint32_t app_usb_ev_rxflvl;

static UCHAR usb_device_framework[] =
{
  /* Device descriptor, 18 bytes. */
  0x12,                       /* bLength                                        */
  0x01,                       /* bDescriptorType: DEVICE                        */
  0x00, 0x02,                 /* bcdUSB 2.00                                    */
  0xEF,                       /* bDeviceClass: Misc (multi-interface function)   */
  0x02,                       /* bDeviceSubClass: Common class                   */
  0x01,                       /* bDeviceProtocol: Interface Association          */
  0x40,                       /* bMaxPacketSize0: 64                            */
  0x83, 0x04,                 /* idVendor 0x0483                                */
  0x40, 0x57,                 /* idProduct 0x5740                               */
  0x00, 0x01,                 /* bcdDevice 1.00                                 */
  0x01,                       /* iManufacturer                                  */
  0x02,                       /* iProduct                                       */
  0x03,                       /* iSerialNumber                                  */
  0x01,                       /* bNumConfigurations                             */

  /* Configuration descriptor, wTotalLength = 75. */
  0x09,                       /* bLength                                        */
  0x02,                       /* bDescriptorType: CONFIGURATION                 */
  0x6A, 0x00,                 /* wTotalLength 106                               */
  0x03,                       /* bNumInterfaces: 3                              */
  0x01,                       /* bConfigurationValue                            */
  0x00,                       /* iConfiguration                                 */
  0x80,                       /* bmAttributes: bus powered                      */
  0x32,                       /* bMaxPower: 100 mA                              */

  /* Interface Association Descriptor: binds the two CDC interfaces into one
     function. Windows needs it to load usbser.sys for a multi-interface CDC
     function, and USBX has a dedicated IAD path that also matches the class. */
  0x08,                       /* bLength                                        */
  0x0B,                       /* bDescriptorType: INTERFACE_ASSOCIATION         */
  0x00,                       /* bFirstInterface: 0                             */
  0x02,                       /* bInterfaceCount: 2                             */
  0x02,                       /* bFunctionClass: CDC                            */
  0x02,                       /* bFunctionSubClass: ACM                         */
  0x01,                       /* bFunctionProtocol: AT commands                 */
  0x00,                       /* iFunction                                      */

  /* Interface 0: CDC communication, one interrupt IN endpoint. */
  0x09, 0x04, 0x00, 0x00, 0x01, 0x02, 0x02, 0x01, 0x00,

  /* Header functional descriptor: CDC 1.10. */
  0x05, 0x24, 0x00, 0x10, 0x01,

  /* Call management: no call handling, data rides on interface 1. */
  0x05, 0x24, 0x01, 0x00, 0x01,

  /* ACM functional descriptor: Set/Get_Line_Coding and line state. */
  0x04, 0x24, 0x02, 0x02,

  /* Union functional descriptor: interface 0 controls interface 1. */
  0x05, 0x24, 0x06, 0x00, 0x01,

  /* Endpoint 0x81: interrupt IN, serial state notifications. */
  0x07, 0x05, 0x81, 0x03, 0x10, 0x00, 0x0A,

  /* Interface 1: CDC data, two bulk endpoints. */
  0x09, 0x04, 0x01, 0x00, 0x02, 0x0A, 0x00, 0x00, 0x00,

  /* Endpoint 0x02: bulk OUT, host to device. */
  0x07, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00,

  /* Endpoint 0x83: bulk IN, device to host. */
  0x07, 0x05, 0x83, 0x02, 0x40, 0x00, 0x00,

  /* IAD for the mass storage function. USBX only binds a class to an
     interface from inside an IAD group in this version, so even the
     single-interface function needs one. */
  0x08,                       /* bLength                                        */
  0x0B,                       /* bDescriptorType: INTERFACE_ASSOCIATION         */
  0x02,                       /* bFirstInterface: 2                             */
  0x01,                       /* bInterfaceCount: 1                             */
  0x08,                       /* bFunctionClass: mass storage                   */
  0x06,                       /* bFunctionSubClass: SCSI transparent            */
  0x50,                       /* bFunctionProtocol: bulk-only transport         */
  0x00,                       /* iFunction                                      */

  /* Interface 2: mass storage, SCSI transparent over bulk-only transport. */
  0x09, 0x04, 0x02, 0x00, 0x02, 0x08, 0x06, 0x50, 0x00,

  /* Endpoints 0x82 / 0x03: MSC bulk IN / OUT. OTG_FS only has EP0..EP3, so
     the MSC function borrows the opposite directions of EP2 and EP3 that the
     CDC function does not use (an endpoint is addressable per direction). */
  0x07, 0x05, 0x82, 0x02, 0x40, 0x00, 0x00,
  0x07, 0x05, 0x03, 0x02, 0x40, 0x00, 0x00,
};

/* USBX 6.x string framework format (see usbx/samples/demo_usbx.c):
     bytes 0-1  language ID, little endian
     byte  2    string index
     byte  3    character count (the stack adds the descriptor header and
                widens to UTF-16 itself)
     bytes 4+   ASCII, not NUL-terminated
   The language ID framework holds only the IDs, no descriptor header. */
static UCHAR usb_language_id_framework[] =
{
  0x09, 0x04, /* US English */
};

static UCHAR usb_string_framework[APP_USB_STRING_MAX];
static ULONG usb_string_framework_length;

/* ------------------------------------------------------------------------- */
/* State                                                                     */
/* ------------------------------------------------------------------------- */
#define USB_EVT_TX      0x01UL
#define USB_EVT_READY   0x02UL

static UCHAR usb_pool[APP_USB_POOL_SIZE] __attribute__((aligned(8)));

static UX_SLAVE_CLASS_CDC_ACM *usb_cdc;
static volatile int usb_connected;
static volatile int usb_ready;
static volatile int usb_dump_active;

static TX_EVENT_FLAGS_GROUP usb_events;

static uint8_t usb_rx_ring[APP_USB_RX_SIZE];
static volatile uint32_t usb_rx_head;
static volatile uint32_t usb_rx_tail;

static uint8_t usb_tx_ring[APP_USB_TX_SIZE];
static volatile uint32_t usb_tx_head;
static volatile uint32_t usb_tx_tail;

static volatile uint32_t usb_rx_bytes;
static volatile uint32_t usb_tx_bytes;
static volatile uint32_t usb_rx_dropped;
static volatile uint32_t usb_tx_dropped;
static volatile uint32_t usb_act_count;
static volatile uint32_t usb_deact_count;

static void usb_cdc_activate(VOID *instance);
static void usb_cdc_deactivate(VOID *instance);
static void usb_cdc_parameter_change(VOID *instance);
static int usb_stack_start(void);
static void usb_push_rx(const uint8_t *data, uint32_t len);

static UX_SLAVE_CLASS_STORAGE_PARAMETER usb_msc_parameter;

static UX_SLAVE_CLASS_CDC_ACM_PARAMETER usb_cdc_parameter =
{
  usb_cdc_activate,
  usb_cdc_deactivate,
  usb_cdc_parameter_change,
};

/* ------------------------------------------------------------------------- */
/* String descriptors                                                        */
/* ------------------------------------------------------------------------- */
static ULONG usb_string_add(ULONG offset, const char *text, UCHAR index)
{
  ULONG len = (ULONG)strlen(text);
  ULONG need = 4U + len;

  /* Refuse to overflow: the framework length is handed straight to USBX, which
     then reads the array from the SETUP interrupt, so one byte too many turns
     into a bus fault instead of a compile error. */
  if ((offset + need) > (ULONG)sizeof(usb_string_framework))
  {
    return offset;
  }
  if (len > 255U)
  {
    len = 255U;
    need = 4U + len;
  }

  usb_string_framework[offset + 0U] = 0x09U;  /* language ID, low          */
  usb_string_framework[offset + 1U] = 0x04U;  /* language ID, high         */
  usb_string_framework[offset + 2U] = index;
  usb_string_framework[offset + 3U] = (UCHAR)len;
  memcpy(&usb_string_framework[offset + 4U], text, len);
  return offset + need;
}

static void usb_build_strings(void)
{
  char serial[24];
  ULONG offset = 0U;

  /* The serial number comes from the 96-bit unique ID so two boards on the
     same host do not collide in the device cache. */
  snprintf(serial, sizeof(serial), "%08lX%08lX",
           (unsigned long)HAL_GetUIDw0(), (unsigned long)HAL_GetUIDw2());

  offset = usb_string_add(offset, "stm32_project", 1U);
  offset = usb_string_add(offset, "H753ZI UsbDataLogger", 2U);
  offset = usb_string_add(offset, serial, 3U);

  usb_string_framework_length = offset;
}

/* ------------------------------------------------------------------------- */
/* Class callbacks (invoked by the USBX device stack)                        */
/* ------------------------------------------------------------------------- */
static void usb_cdc_activate(VOID *instance)
{
  UX_SLAVE_CLASS_CDC_ACM_LINE_CODING_PARAMETER coding;
  UX_SLAVE_CLASS_CDC_ACM_LINE_STATE_PARAMETER state;

  usb_cdc = (UX_SLAVE_CLASS_CDC_ACM *)instance;

  /* Present 115200 8N1 until the host overrides it; some terminals refuse to
     open a port that has never been configured. */
  coding.ux_slave_class_cdc_acm_parameter_baudrate = 115200UL;
  coding.ux_slave_class_cdc_acm_parameter_data_bit = 8U;
  coding.ux_slave_class_cdc_acm_parameter_parity = 0U;
  coding.ux_slave_class_cdc_acm_parameter_stop_bit = 0U;
  (void)ux_device_class_cdc_acm_ioctl(usb_cdc,
                                      UX_SLAVE_CLASS_CDC_ACM_IOCTL_SET_LINE_CODING,
                                      &coding);

  state.ux_slave_class_cdc_acm_parameter_dtr = 1U;
  (void)ux_device_class_cdc_acm_ioctl(usb_cdc,
                                      UX_SLAVE_CLASS_CDC_ACM_IOCTL_SET_LINE_STATE,
                                      &state);

  /* Bound every transfer so the reader thread cannot park inside USBX and
     miss its heartbeat; the watchdog would then reset a link that is merely
     idle. Values are ThreadX ticks. */
  (void)ux_device_class_cdc_acm_ioctl(usb_cdc,
                                      UX_SLAVE_CLASS_CDC_ACM_IOCTL_SET_READ_TIMEOUT,
                                      (VOID *)(ALIGN_TYPE)APP_USB_READ_TIMEOUT);
  (void)ux_device_class_cdc_acm_ioctl(usb_cdc,
                                      UX_SLAVE_CLASS_CDC_ACM_IOCTL_SET_WRITE_TIMEOUT,
                                      (VOID *)(ALIGN_TYPE)APP_USB_WRITE_TIMEOUT);

  usb_rx_head = 0U;
  usb_rx_tail = 0U;
  usb_tx_head = 0U;
  usb_tx_tail = 0U;
  usb_act_count++;
  usb_connected = 1;
}

static void usb_cdc_deactivate(VOID *instance)
{
  (void)instance;

  usb_deact_count++;
  usb_connected = 0;
  usb_cdc = UX_NULL;
}

static void usb_cdc_parameter_change(VOID *instance)
{
  (void)instance;
}

/* ------------------------------------------------------------------------- */
/* Stack start                                                               */
/* ------------------------------------------------------------------------- */
static int usb_stack_start(void)
{
  if (ux_system_initialize(usb_pool, sizeof(usb_pool), UX_NULL, 0U) != UX_SUCCESS)
  {
    app_log_printf("usb: ux_system_initialize failed (pool %lu B)\r\n",
                   (unsigned long)sizeof(usb_pool));
    return -1;
  }

  hpcd_USB_FS.Instance = USB_OTG_FS;
  hpcd_USB_FS.Init.dev_endpoints = 4U;          /* OTG_FS: EP0..EP3 */
  hpcd_USB_FS.Init.speed = PCD_SPEED_FULL;
  hpcd_USB_FS.Init.dma_enable = DISABLE;
  hpcd_USB_FS.Init.phy_itface = PCD_PHY_EMBEDDED;
  hpcd_USB_FS.Init.Sof_enable = DISABLE;
  hpcd_USB_FS.Init.low_power_enable = DISABLE;
  hpcd_USB_FS.Init.lpm_enable = DISABLE;
  hpcd_USB_FS.Init.battery_charging_enable = DISABLE;
  hpcd_USB_FS.Init.vbus_sensing_enable = DISABLE;
  if (HAL_PCD_Init(&hpcd_USB_FS) != HAL_OK)
  {
    app_log_printf("usb: HAL_PCD_Init failed\r\n");
    return -1;
  }

  /* The HAL never programs the FIFO sizes (USB_DevInit only zeroes DIEPTXF),
     so they keep their reset values - and the EP0 Tx FIFO comes up with a
     16-byte depth, i.e. smaller than one 64-byte control packet. The host then
     retries GET_DESCRIPTOR(DEVICE) and gives up: enumeration dies before
     SET_ADDRESS while every status register still reads healthy.
     OTG_FS has 320 words (1280 B) of FIFO RAM in total; this uses 288. */
  if ((HAL_PCDEx_SetRxFiFo(&hpcd_USB_FS, 96U) != HAL_OK) ||       /* 384 B */
      (HAL_PCDEx_SetTxFiFo(&hpcd_USB_FS, 0U, 64U) != HAL_OK) ||   /* EP0 256 B */
      (HAL_PCDEx_SetTxFiFo(&hpcd_USB_FS, 1U, 16U) != HAL_OK) ||   /* EP1 IN   */
      (HAL_PCDEx_SetTxFiFo(&hpcd_USB_FS, 2U, 64U) != HAL_OK) ||   /* EP2 IN   */
      (HAL_PCDEx_SetTxFiFo(&hpcd_USB_FS, 3U, 32U) != HAL_OK))     /* EP3 IN   */
  {
    return -1;
  }

  app_msc_params_init(&usb_msc_parameter);

  /* No high-speed port on this board: the HS slot gets a zero length. */
  if (ux_device_stack_initialize(UX_NULL, 0U,
                                 usb_device_framework,
                                 (ULONG)sizeof(usb_device_framework),
                                 usb_string_framework,
                                 usb_string_framework_length,
                                 usb_language_id_framework,
                                 (ULONG)sizeof(usb_language_id_framework),
                                 UX_NULL) != UX_SUCCESS)
  {
    app_log_printf("usb: ux_device_stack_initialize failed\r\n");
    return -1;
  }

  /* Interface 0 is the CDC communication interface; USBX derives the data
     interface from the union descriptor. */
  if (ux_device_stack_class_register(_ux_system_slave_class_cdc_acm_name,
                                     ux_device_class_cdc_acm_entry,
                                     1U, 0U,
                                     &usb_cdc_parameter) != UX_SUCCESS)
  {
    app_log_printf("usb: cdc class register failed\r\n");
    return -1;
  }

  /* Interface 2 of configuration 1 is the mass storage function. */
  if (ux_device_stack_class_register(_ux_system_slave_class_storage_name,
                                     ux_device_class_storage_entry,
                                     1U, 2U,
                                     &usb_msc_parameter) != UX_SUCCESS)
  {
    app_log_printf("usb: storage class register failed\r\n");
    return -1;
  }

  if (ux_dcd_stm32_initialize((ULONG)USB_OTG_FS,
                              (ULONG)&hpcd_USB_FS) != UX_SUCCESS)
  {
    app_log_printf("usb: dcd initialize failed\r\n");
    return -1;
  }

  if (HAL_PCD_Start(&hpcd_USB_FS) != HAL_OK)
  {
    app_log_printf("usb: HAL_PCD_Start failed\r\n");
    return -1;
  }

  return 0;
}

/* ------------------------------------------------------------------------- */
/* Rings                                                                     */
/* ------------------------------------------------------------------------- */
static void usb_push_rx(const uint8_t *data, uint32_t len)
{
  for (uint32_t i = 0U; i < len; i++)
  {
    uint32_t next = (usb_rx_head + 1U) & (APP_USB_RX_SIZE - 1U);

    if (next == usb_rx_tail)
    {
      usb_rx_dropped++;
      continue;
    }
    usb_rx_ring[usb_rx_head] = data[i];
    __DMB();
    usb_rx_head = next;
  }
  usb_rx_bytes += len;
}

uint32_t app_usb_read(uint8_t *buffer, uint32_t max)
{
  uint32_t count = 0U;

  while ((count < max) && (usb_rx_tail != usb_rx_head))
  {
    buffer[count++] = usb_rx_ring[usb_rx_tail];
    __DMB();
    usb_rx_tail = (usb_rx_tail + 1U) & (APP_USB_RX_SIZE - 1U);
  }
  return count;
}

void app_usb_write(const char *data, uint32_t len)
{
  if ((data == NULL) || (len == 0U) || (usb_connected == 0) ||
      (usb_ready == 0) || (usb_dump_active != 0))
  {
    return;
  }

  for (uint32_t i = 0U; i < len; i++)
  {
    uint32_t next = (usb_tx_head + 1U) & (APP_USB_TX_SIZE - 1U);

    if (next == usb_tx_tail)
    {
      usb_tx_dropped++;
      continue;
    }
    usb_tx_ring[usb_tx_head] = (uint8_t)data[i];
    __DMB();
    usb_tx_head = next;
  }
  (void)tx_event_flags_set(&usb_events, USB_EVT_TX, TX_OR);
}

/* ------------------------------------------------------------------------- */
/* Threads                                                                   */
/* ------------------------------------------------------------------------- */
void app_usb_rx_thread_entry(ULONG thread_input)
{
  uint8_t buffer[64];

  (void)thread_input;

  usb_build_strings();

  if (usb_stack_start() != 0)
  {
    app_log_printf("USB init failed: no virtual COM port on this boot\r\n");
    for (;;)
    {
      app_hb_mark(APP_HB_USB_RX);
      tx_thread_sleep(APP_MS_TO_TICKS(500));
    }
  }

  usb_ready = 1;
  (void)tx_event_flags_set(&usb_events, USB_EVT_READY, TX_OR);
  app_log_printf("USB cdc ready vid=0483 pid=5740 on OTG_FS\r\n");

  for (;;)
  {
    ULONG actual = 0U;
    UINT status;

    app_hb_mark(APP_HB_USB_RX);

    if ((usb_connected == 0) || (usb_cdc == UX_NULL))
    {
      tx_thread_sleep(APP_MS_TO_TICKS(20));
      continue;
    }

    status = ux_device_class_cdc_acm_read(usb_cdc, buffer,
                                          (ULONG)sizeof(buffer), &actual);
    if ((status == UX_SUCCESS) && (actual > 0U))
    {
      usb_push_rx(buffer, (uint32_t)actual);
    }
    else
    {
      /* Do not trust the class to block: when it returns immediately (nothing
         to read, or an error while the host is mid-enumeration) this loop
         would spin at priority 9 and starve every thread below it - including
         the one that feeds the watchdog, which then resets the board. */
      tx_thread_sleep(1);
    }
  }
}

void app_usb_tx_thread_entry(ULONG thread_input)
{
  uint8_t buffer[256];

  (void)thread_input;

  for (;;)
  {
    ULONG flags = 0U;
    uint32_t count = 0U;
    ULONG actual = 0U;

    app_hb_mark(APP_HB_USB_TX);

    (void)tx_event_flags_get(&usb_events, USB_EVT_TX | USB_EVT_READY,
                             TX_OR_CLEAR, &flags, APP_MS_TO_TICKS(100));

    if ((usb_connected == 0) || (usb_cdc == UX_NULL))
    {
      usb_tx_head = 0U;
      usb_tx_tail = 0U;
      continue;
    }

    /* A blocking dump owns the pipe; a queued log line spliced into the middle
       of a file transfer would corrupt it. */
    if (usb_dump_active != 0)
    {
      continue;
    }

    while ((count < sizeof(buffer)) && (usb_tx_tail != usb_tx_head))
    {
      buffer[count++] = usb_tx_ring[usb_tx_tail];
      __DMB();
      usb_tx_tail = (usb_tx_tail + 1U) & (APP_USB_TX_SIZE - 1U);
    }

    if (count == 0U)
    {
      continue;
    }

    if (ux_device_class_cdc_acm_write(usb_cdc, buffer, (ULONG)count, &actual) == UX_SUCCESS)
    {
      usb_tx_bytes += (uint32_t)actual;
    }
    else
    {
      /* The host stopped reading; drop the frame instead of retrying forever,
         otherwise a detached terminal would stall every later log line. */
      usb_tx_dropped += (uint32_t)(count - actual);
      usb_tx_tail = usb_tx_head;
    }
  }
}

/* ------------------------------------------------------------------------- */
/* Blocking send                                                             */
/* ------------------------------------------------------------------------- */
void app_usb_set_dump(int on)
{
  usb_dump_active = (on != 0) ? 1 : 0;
}

int app_usb_send_blocking(const uint8_t *data, uint32_t len)
{
  uint32_t sent = 0U;

  if ((usb_connected == 0) || (usb_cdc == UX_NULL) || (data == NULL))
  {
    return -1;
  }

  while (sent < len)
  {
    ULONG chunk = (ULONG)((len - sent) > 512U ? 512U : (len - sent));
    ULONG actual = 0U;

    if (ux_device_class_cdc_acm_write(usb_cdc, (UCHAR *)&data[sent], chunk, &actual) != UX_SUCCESS)
    {
      return -1;
    }
    usb_tx_bytes += (uint32_t)actual;
    sent += (uint32_t)actual;
    if (actual == 0U)
    {
      return -1;
    }
  }
  return 0;
}

int app_usb_flush(uint32_t timeout_ticks)
{
  uint32_t waited = 0U;

  while ((usb_tx_tail != usb_tx_head) && (waited < timeout_ticks))
  {
    tx_thread_sleep(1);
    waited++;
  }
  return (usb_tx_tail == usb_tx_head) ? 0 : -1;
}

/* ------------------------------------------------------------------------- */
/* Reporting                                                                 */
/* ------------------------------------------------------------------------- */
int app_usb_connected(void)
{
  return (usb_connected != 0) ? 1 : 0;
}

int app_usb_ready(void)
{
  return (usb_ready != 0) ? 1 : 0;
}

void app_usb_report(void)
{
  app_log_printf("USB ready=%d connected=%d rx=%lu tx=%lu rx_drop=%lu tx_drop=%lu "
                 "act=%lu deact=%lu\r\n",
                 (usb_ready != 0) ? 1 : 0,
                 (usb_connected != 0) ? 1 : 0,
                 (unsigned long)usb_rx_bytes,
                 (unsigned long)usb_tx_bytes,
                 (unsigned long)usb_rx_dropped,
                 (unsigned long)usb_tx_dropped,
                 (unsigned long)usb_act_count,
                 (unsigned long)usb_deact_count);
}

void app_usb_report_regs(void)
{
  /* The USBX state machine is the authoritative answer on whether the host
     talked to us: 3 = default, 4 = addressed, 5 = configured. GINTSTS flags
     are cleared by the handler as it services them, so a zero proves nothing. */
  app_log_printf("USB DEV state=%lu dcd=%lu pcd=%lu irq=%lu\r\n",
                 (unsigned long)_ux_system_slave->ux_system_slave_device.ux_slave_device_state,
                 (unsigned long)_ux_system_slave->ux_system_slave_dcd.ux_slave_dcd_status,
                 (unsigned long)hpcd_USB_FS.State,
                 (unsigned long)app_usb_irq_count);
  app_log_printf("USB IRQ seen=0x%08lx (bit3=SOF 4=RXFLVL 12=USBRST 13=ENUMDNE 15=EOPF)\r\n",
                 (unsigned long)app_usb_irq_sts_seen);
  app_log_printf("USB REG gintsts=0x%08lx gotgctl=0x%08lx dsts=0x%08lx dctl=0x%08lx\r\n",
                 (unsigned long)USB_OTG_FS->GINTSTS,
                 (unsigned long)USB_OTG_FS->GOTGCTL,
                 (unsigned long)USB_DEV->DSTS,
                 (unsigned long)USB_DEV->DCTL);
  app_log_printf("USB EV rst=%lu enum=%lu rxflvl=%lu setup=0x%08lx%08lx "
                 "ep0_stall=%lu ep0_xfer=%lu\r\n",
                 (unsigned long)app_usb_ev_reset,
                 (unsigned long)app_usb_ev_enumdne,
                 (unsigned long)app_usb_ev_rxflvl,
                 (unsigned long)hpcd_USB_FS.Setup[1],
                 (unsigned long)hpcd_USB_FS.Setup[0],
                 (unsigned long)hpcd_USB_FS.IN_ep[0].is_stall,
                 (unsigned long)hpcd_USB_FS.IN_ep[0].xfer_count);
  app_log_printf("USB FIFO rxfsiz=%lu tx0=%lu tx1=%lu tx3=%lu\r\n",
                 (unsigned long)USB_OTG_FS->GRXFSIZ,
                 (unsigned long)(USB_OTG_FS->DIEPTXF0_HNPTXFSIZ >> 16),
                 (unsigned long)(USB_OTG_FS->DIEPTXF[0] >> 16),
                 (unsigned long)(USB_OTG_FS->DIEPTXF[2] >> 16));
  app_log_printf("USB CFG gccfg=0x%08lx gusbcfg=0x%08lx gahbcfg=0x%08lx\r\n",
                 (unsigned long)USB_OTG_FS->GCCFG,
                 (unsigned long)USB_OTG_FS->GUSBCFG,
                 (unsigned long)USB_OTG_FS->GAHBCFG);
  app_log_printf("USB CLK cr=0x%08lx d2ccip2r=0x%08lx usbsel=%lu hsi48rdy=%lu\r\n",
                 (unsigned long)RCC->CR,
                 (unsigned long)RCC->D2CCIP2R,
                 (unsigned long)((RCC->D2CCIP2R >> RCC_D2CCIP2R_USBSEL_Pos) & 3U),
                 (unsigned long)((RCC->CR >> 27) & 1U));
  app_log_printf("USB PAD moder=0x%08lx idr=0x%08lx dp=%lu dm=%lu vbus=%lu\r\n",
                 (unsigned long)GPIOA->MODER,
                 (unsigned long)GPIOA->IDR,
                 (unsigned long)((GPIOA->IDR >> 12) & 1U),
                 (unsigned long)((GPIOA->IDR >> 11) & 1U),
                 (unsigned long)((GPIOA->IDR >> 9) & 1U));   /* PA9 = CN13 VBUS */
}

/* Toggle the D+ pull-up and report the pad level in both states. This tells
   "the transceiver never drives the pull-up" apart from "the cable/host side
   is not connected", which the row of status bits cannot. */
void app_usb_pullup_test(void)
{
  /* USB33RDY is only meaningful once the VDD33USB detector (USB33DEN) is on,
     which HAL_PWREx_EnableUSBVoltageDetector() did during the PCD MSP init.
     Never enable the internal regulator here: this board feeds VDD33USB from
     3V3, and a set USBREGEN survives resets and silently kills the pull-up. */
  app_log_printf("PWR cr3=0x%08lx deny=%lu ready=%lu regen=%lu\r\n",
                 (unsigned long)PWR->CR3,
                 (unsigned long)((PWR->CR3 >> 24) & 1U),
                 (unsigned long)((PWR->CR3 >> 26) & 1U),
                 (unsigned long)((PWR->CR3 >> 25) & 1U));

  app_log_printf("PAD now   dp=%lu dm=%lu dctl=0x%08lx dsts=0x%08lx\r\n",
                 (unsigned long)((GPIOA->IDR >> 12) & 1U),
                 (unsigned long)((GPIOA->IDR >> 11) & 1U),
                 (unsigned long)USB_DEV->DCTL, (unsigned long)USB_DEV->DSTS);

  USB_DEV->DCTL |= USB_OTG_DCTL_SDIS;
  for (volatile uint32_t i = 0U; i < 400000U; i++)
  {
  }
  app_log_printf("PAD sdis=1 dp=%lu dm=%lu dctl=0x%08lx\r\n",
                 (unsigned long)((GPIOA->IDR >> 12) & 1U),
                 (unsigned long)((GPIOA->IDR >> 11) & 1U),
                 (unsigned long)USB_DEV->DCTL);

  USB_DEV->DCTL &= ~USB_OTG_DCTL_SDIS;
  for (volatile uint32_t i = 0U; i < 400000U; i++)
  {
  }
  app_log_printf("PAD sdis=0 dp=%lu dm=%lu dctl=0x%08lx dsts=0x%08lx gintsts=0x%08lx\r\n",
                 (unsigned long)((GPIOA->IDR >> 12) & 1U),
                 (unsigned long)((GPIOA->IDR >> 11) & 1U),
                 (unsigned long)USB_DEV->DCTL, (unsigned long)USB_DEV->DSTS,
                 (unsigned long)USB_OTG_FS->GINTSTS);
}

/* Simulate a cable replug: drop the D+ pull-up briefly. Linux gives up on a
   port after a failed enumeration and only retries on a physical disconnect,
   so this is the only way to get a clean second chance without touching the
   hardware. */
void app_usb_reconnect(void)
{
  app_usb_irq_count = 0U;
  app_usb_irq_sts_seen = 0U;
  USB_DEV->DCTL |= USB_OTG_DCTL_SDIS;
  tx_thread_sleep(APP_MS_TO_TICKS(200));
  USB_DEV->DCTL &= ~USB_OTG_DCTL_SDIS;
  app_log_printf("USB reconnect done\r\n");
}

void app_usb_system_init(void)
{
  if (tx_event_flags_create(&usb_events, "usb-events") != TX_SUCCESS)
  {
    Error_Handler();
  }
}

/* ------------------------------------------------------------------------- */
/* PCD low level                                                             */
/* ------------------------------------------------------------------------- */
void HAL_PCD_MspInit(PCD_HandleTypeDef *hpcd)
{
  GPIO_InitTypeDef gpio = {0};
  RCC_PeriphCLKInitTypeDef clk = {0};

  if (hpcd->Instance != USB_OTG_FS)
  {
    return;
  }

  /* 48 MHz from HSI48, trimmed by the CRS against the USB SOF.
     Deliberately NOT PLL3Q: HAL_RCCEx_PeriphCLKConfig() reprograms whatever
     PLL the selection struct names, and PLL3 needs a fully populated PLL2
     field to keep the ADC's 36 MHz kernel clock alive. HSI48 touches no PLL
     at all, so the acquisition and SPI clock tree cannot be disturbed. */
  RCC->CR |= RCC_CR_HSI48ON;
  while ((RCC->CR & RCC_CR_HSI48RDY) == 0U)
  {
  }
  clk.PeriphClockSelection = RCC_PERIPHCLK_USB;
  clk.UsbClockSelection = RCC_USBCLKSOURCE_HSI48;
  if (HAL_RCCEx_PeriphCLKConfig(&clk) != HAL_OK)
  {
    Error_Handler();
  }

  __HAL_RCC_CRS_CLK_ENABLE();
  LL_CRS_SetSyncDivider(LL_CRS_SYNC_DIV_1);
  LL_CRS_SetSyncSignalSource(LL_CRS_SYNC_SOURCE_USB);
  LL_CRS_SetSyncPolarity(LL_CRS_SYNC_POLARITY_RISING);
  LL_CRS_SetReloadCounter(LL_CRS_RELOADVALUE_DEFAULT);
  LL_CRS_SetFreqErrorLimit(LL_CRS_ERRORLIMIT_DEFAULT);
  LL_CRS_EnableFreqErrorCounter();
  LL_CRS_EnableAutoTrimming();

  /* NUCLEO-144 boards feed VDD33USB from the 3V3 rail (UM2407 SB13 ON), i.e. an
     external supply, so the internal USB regulator has to stay bypassed.
     USBREGEN is NOT cleared by a system reset: an earlier attempt that enabled
     it leaves VDD33USB unpowered and USB33RDY stuck at 0, which silently kills
     the D+ pull-up while every status register still looks healthy. */
  PWR->CR3 &= ~PWR_CR3_USBREGEN;
  HAL_PWREx_EnableUSBVoltageDetector();

  __HAL_RCC_USB_OTG_FS_CLK_ENABLE();

  /* PA11 = DM, PA12 = DP, alternate function 10. On H7 these pads are not
     pre-wired to the controller the way the H5 DRD pads are. */
  __HAL_RCC_GPIOA_CLK_ENABLE();
  gpio.Pin = GPIO_PIN_9;                     /* VBUS sense (SB23) */
  gpio.Mode = GPIO_MODE_INPUT;
  gpio.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &gpio);

  gpio.Pin = GPIO_PIN_11 | GPIO_PIN_12;
  gpio.Mode = GPIO_MODE_AF_PP;
  gpio.Pull = GPIO_NOPULL;
  gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
  gpio.Alternate = GPIO_AF10_OTG1_FS;
  HAL_GPIO_Init(GPIOA, &gpio);

  HAL_NVIC_SetPriority(OTG_FS_IRQn, 6U, 0U);
  HAL_NVIC_EnableIRQ(OTG_FS_IRQn);
}
