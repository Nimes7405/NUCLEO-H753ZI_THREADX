#ifndef APP_SDSPI_H
#define APP_SDSPI_H

#include <stdint.h>

/*
 * MicroSD card accessed in SPI mode on SPI1.
 *
 *   SCK  = PA5   (Arduino D13)
 *   MISO = PG9   (Arduino D12)
 *   MOSI = PB5   (Arduino D11)
 *   CS   = PD14  (Arduino D10, plain GPIO so the card can be released early)
 *
 * All calls are blocking and must not run concurrently.
 */

#define APP_SD_BLOCK_SIZE   512U

/* Creates the block-level mutex that keeps FileX and the USB mass-storage class
   from interleaving transfers. Call from tx_application_define(). */
void app_sdspi_lock_init(void);

/* 0 on success, negative on failure. Safe to call repeatedly. */
int app_sdspi_init(void);
/* Non-zero once a card completed the SPI-mode initialisation sequence. */
int app_sdspi_ready(void);
void app_sdspi_info(void);
/* Dump the raw bytes of one CMD0 exchange (bus-level diagnosis). */
void app_sdspi_probe(void);
void app_sdspi_pins(void);
void app_sdspi_miso(void);
/* Step of the last init attempt that failed: 0 none, 1 CMD0, 2 CMD8 echo,
   3 CMD8 unexpected, 4 CMD55, 5 ACMD41 error, 6 ACMD41 never left idle,
   7 CMD58, 8 CMD16. */
uint32_t app_sdspi_init_step(void);
void app_sdspi_echo(void);
void app_sdspi_jump(void);
void app_sdspi_read_probe(uint32_t lba);
/* Card capacity in 512-byte blocks (0 when no card is present). */
uint32_t app_sdspi_blocks(void);
/* 1 when the card uses block addresses, 0 when it uses byte addresses. */
uint32_t app_sdspi_block_addressed(void);

int app_sdspi_read_block(uint32_t lba, uint8_t *buf);
/* Consecutive blocks in one CMD18 transaction. Worth it from ~4 blocks up: the
   command, its response and the closing CMD12 are then paid once, not per
   sector. Falls back to the single-block path for count == 1. */
int app_sdspi_read_blocks(uint32_t lba, uint8_t *buf, uint32_t count);
int app_sdspi_write_block(uint32_t lba, const uint8_t *buf);
/* Consecutive blocks in one CMD25 transaction, closed with a stop-tran token.
   Falls back to the single-block path for count == 1. */
int app_sdspi_write_blocks(uint32_t lba, const uint8_t *buf, uint32_t count);

/* Reads 8 blocks both ways, diffs them, then times 1/4/8 blocks per CMD18. */
void app_sdspi_bench(void);
/* Sustained read over a moving window; `megabytes` of it. Catches the lock-up
   that only appears after a long burst. */
void app_sdspi_soak(uint32_t megabytes);

/* op: 1=CMD17 r1, 2=data token, 3=CMD24 r1, 4=data response,
   4=CMD18 r1, 5=CMD18 data token */
void app_sdspi_last_error(uint32_t *op, uint32_t *code, uint32_t *lba);
/* Manual CS / clock control for wiring checks with a meter. */
void app_sdspi_set_cs(uint32_t level);
void app_sdspi_clock_burst(uint32_t count);

#endif
