#ifndef UX_USER_H
#define UX_USER_H

/* Only the device side of USBX is linked: one CDC-ACM instance, no host
   stack. Anything not overridden here keeps its ux_port.h default. */

/* CDC-ACM (interface 0) + mass storage (interface 2). */
#define UX_MAX_SLAVE_CLASS_DRIVER       2U
/* Indexed by bInterfaceNumber, so it must cover 0..2. */
#define UX_MAX_SLAVE_INTERFACES         4U

#define UX_MAX_SLAVE_LUN                1U

/* Per-endpoint transfer buffer. The storage class sizes a media_read() call as
   min(request, this) / block_length, so 512 forces one CMD17 per sector; 4096
   lets it ask for eight blocks and the driver collapse them into one CMD18.
   Every endpoint takes this many bytes from the USBX pool. */
#define UX_SLAVE_REQUEST_DATA_MAX_LENGTH  4096U

/* OTG_FS only has EP0..EP3, so the CDC and mass-storage functions have to
   share endpoint *numbers* in opposite directions (e.g. EP2 OUT for CDC data,
   EP2 IN for MSC). Without this define the STM32 DCD keeps one slot per
   endpoint number and rejects the second one with UX_NO_ED_AVAILABLE. */
#define UX_DEVICE_BIDIRECTIONAL_ENDPOINT_SUPPORT

#ifndef UX_THREAD_STACK_SIZE
#define UX_THREAD_STACK_SIZE            (1024)
#endif

#endif
