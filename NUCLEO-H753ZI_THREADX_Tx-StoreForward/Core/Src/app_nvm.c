/**
  ******************************************************************************
  * @file    Core/Src/app_nvm.c
  * @brief   EEPROM emulation in the last two sectors of Flash bank 2.
  *
  *   Bank 2 sectors 6 and 7 (0x081C0000 and 0x081E0000, 128 KB each) are
  *   reserved for parameters and excluded from the image by the linker
  *   script. Records are 32-byte Flash words:
  *
  *     offset  field
  *     0       magic      0x314D564E ("NVM1")
  *     4       version    1
  *     8       seq        monotonic sequence, +1 per save
  *     12      dest_ip    telemetry destination (host byte order)
  *     16      dest_port
  *     20      flags
  *     24      reserved   0
  *     28      crc32      IEEE CRC-32 over bytes 0..27
  ******************************************************************************
  */

#include "app_nvm.h"
#include "app_config.h"
#include "app_console.h"
#include "main.h"

#include <stddef.h>
#include <string.h>

#define NVM_MAGIC          0x314D564EUL   /* "NVM1" */
#define NVM_VERSION        1U
#define NVM_RECORD_BYTES   32U
#define NVM_SLOT_COUNT     ((128U * 1024U) / NVM_RECORD_BYTES)

#define NVM_SECTOR_0       6U             /* bank 2 sector 6 -> 0x081C0000 */
#define NVM_SECTOR_1       7U             /* bank 2 sector 7 -> 0x081E0000 */
#define NVM_ADDR_0         0x081C0000UL
#define NVM_ADDR_1         0x081E0000UL

typedef struct
{
  uint32_t magic;
  uint32_t version;
  uint32_t seq;
  uint32_t dest_ip;
  uint32_t dest_port;
  uint32_t flags;
  uint32_t reserved;
  uint32_t crc;
} nvm_record_t;

typedef char nvm_record_size_check[(sizeof(nvm_record_t) == NVM_RECORD_BYTES) ? 1 : -1];

static const uint32_t nvm_addr[2] = {NVM_ADDR_0, NVM_ADDR_1};
static const uint32_t nvm_sector[2] = {NVM_SECTOR_0, NVM_SECTOR_1};

static app_nvm_params_t nvm_current;
static uint32_t nvm_active;
static uint32_t nvm_seq_cur;
static uint32_t nvm_valid;
static uint32_t nvm_writes_count;
static uint32_t nvm_erases_count;
volatile uint32_t nvm_last_status;

static const uint32_t nvm_crc_nibble[16] = {
    0x00000000UL, 0x1DB71064UL, 0x3B6E20C8UL, 0x26D930ACUL,
    0x76DC4190UL, 0x6B6B51F4UL, 0x4DB26158UL, 0x5005713CUL,
    0xEDB88320UL, 0xF00F9344UL, 0xD6D6A3E8UL, 0xCB61B38CUL,
    0x9B64C2B0UL, 0x86D3D2D4UL, 0xA00AE278UL, 0xBDBDF21CUL,
};

static uint32_t nvm_crc32(const uint8_t *p, uint32_t len)
{
  uint32_t crc = 0xFFFFFFFFUL;

  for (uint32_t i = 0U; i < len; i++)
  {
    crc ^= p[i];
    crc = (crc >> 4) ^ nvm_crc_nibble[crc & 0x0FU];
    crc = (crc >> 4) ^ nvm_crc_nibble[crc & 0x0FU];
  }
  return crc ^ 0xFFFFFFFFUL;
}

static void nvm_defaults(app_nvm_params_t *out)
{
  out->dest_ip   = APP_TELEM_DEST_IP;
  out->dest_port = APP_TELEM_DEST_PORT;
  out->flags     = APP_NVM_FLAG_BUF_ENABLE;
}

static int nvm_record_valid(const nvm_record_t *rec)
{
  if ((rec->magic != NVM_MAGIC) || (rec->version != NVM_VERSION))
  {
    return 0;
  }
  if (rec->dest_ip == 0U)
  {
    return 0;
  }
  if ((rec->dest_port == 0U) || (rec->dest_port > 65535U))
  {
    return 0;
  }
  if ((rec->flags & ~APP_NVM_FLAG_BUF_ENABLE) != 0U)
  {
    return 0;
  }
  return (nvm_crc32((const uint8_t *)rec, (uint32_t)offsetof(nvm_record_t, crc)) == rec->crc)
             ? 1 : 0;
}

static void nvm_read_slot(uint32_t addr, nvm_record_t *out)
{
  memcpy(out, (const void *)(uintptr_t)addr, sizeof(*out));
}

static int nvm_slot_erased(uint32_t addr)
{
  const volatile uint32_t *p = (const volatile uint32_t *)(uintptr_t)addr;

  for (uint32_t i = 0U; i < (NVM_RECORD_BYTES / 4U); i++)
  {
    if (p[i] != 0xFFFFFFFFUL)
    {
      return 0;
    }
  }
  return 1;
}

static int nvm_find_free(uint32_t base, uint32_t *out_addr)
{
  for (uint32_t slot = 0U; slot < NVM_SLOT_COUNT; slot++)
  {
    uint32_t addr = base + (slot * NVM_RECORD_BYTES);

    if (nvm_slot_erased(addr) != 0)
    {
      *out_addr = addr;
      return 0;
    }
  }
  return -1;
}

static int nvm_program_record(uint32_t addr, const nvm_record_t *rec)
{
  nvm_record_t verify;
  HAL_StatusTypeDef hs;

  HAL_FLASH_Unlock();
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS_BANK2);
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP_BANK2);
  hs = HAL_FLASH_Program(FLASH_TYPEPROGRAM_FLASHWORD, addr, (uint32_t)(uintptr_t)rec);
  HAL_FLASH_Lock();
  nvm_last_status = (uint32_t)hs;
  if (hs != HAL_OK)
  {
    return -1;
  }

  SCB_InvalidateDCache_by_Addr((void *)(uintptr_t)addr, (int32_t)NVM_RECORD_BYTES);
  nvm_read_slot(addr, &verify);
  if (memcmp(&verify, rec, sizeof(verify)) != 0)
  {
    return -2;
  }
  return 0;
}

static int nvm_erase_sector(uint32_t index)
{
  FLASH_EraseInitTypeDef erase = {0};
  uint32_t sector_error = 0U;
  HAL_StatusTypeDef hs;

  HAL_FLASH_Unlock();
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_ALL_ERRORS_BANK2);
  erase.TypeErase = FLASH_TYPEERASE_SECTORS;
  erase.Banks = FLASH_BANK_2;
  erase.Sector = nvm_sector[index];
  erase.NbSectors = 1U;
  erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;
  hs = HAL_FLASHEx_Erase(&erase, &sector_error);
  HAL_FLASH_Lock();
  nvm_last_status = (uint32_t)hs;
  if (hs != HAL_OK)
  {
    return -1;
  }
  /* The whole sector changed; drop every cached line of it, not just the
     first Flash word, or nvm_find_free() would keep seeing the old records. */
  SCB_InvalidateDCache_by_Addr((void *)(uintptr_t)nvm_addr[index],
                               (int32_t)(128U * 1024U));
  nvm_erases_count++;
  return 0;
}

void app_nvm_init(void)
{
  nvm_record_t rec;
  nvm_record_t best;
  uint32_t best_seq = 0U;
  int best_sector = -1;

  nvm_defaults(&nvm_current);
  nvm_active = 0U;
  nvm_seq_cur = 0U;
  nvm_valid = 0U;
  nvm_last_status = 0U;

  for (uint32_t s = 0U; s < 2U; s++)
  {
    for (uint32_t slot = 0U; slot < NVM_SLOT_COUNT; slot++)
    {
      uint32_t addr = nvm_addr[s] + (slot * NVM_RECORD_BYTES);
      const volatile uint32_t *magic = (const volatile uint32_t *)(uintptr_t)addr;

      if (*magic != NVM_MAGIC)
      {
        continue;
      }
      nvm_read_slot(addr, &rec);
      if (nvm_record_valid(&rec) == 0)
      {
        continue;
      }
      if ((best_sector < 0) || (rec.seq > best_seq))
      {
        best = rec;
        best_seq = rec.seq;
        best_sector = (int)s;
      }
    }
  }

  if (best_sector >= 0)
  {
    nvm_valid = 1U;
    nvm_active = (uint32_t)best_sector;
    nvm_seq_cur = best.seq;
    nvm_current.dest_ip = best.dest_ip;
    nvm_current.dest_port = best.dest_port;
    nvm_current.flags = best.flags;
  }
}

void app_nvm_current(app_nvm_params_t *out)
{
  if (out != NULL)
  {
    *out = nvm_current;
  }
}

int app_nvm_valid(void)
{
  return (nvm_valid != 0U) ? 0 : -1;
}

int app_nvm_save(const app_nvm_params_t *params)
{
  nvm_record_t rec __attribute__((aligned(32)));
  uint32_t free_addr = 0U;
  int rc;

  if (params == NULL)
  {
    return -1;
  }
  if ((params->dest_ip == 0U) || (params->dest_port == 0U) ||
      (params->dest_port > 65535U) ||
      ((params->flags & ~APP_NVM_FLAG_BUF_ENABLE) != 0U))
  {
    return -2;
  }

  memset(&rec, 0, sizeof(rec));
  rec.magic = NVM_MAGIC;
  rec.version = NVM_VERSION;
  rec.seq = nvm_seq_cur + 1U;
  rec.dest_ip = params->dest_ip;
  rec.dest_port = params->dest_port;
  rec.flags = params->flags;
  rec.reserved = 0U;
  rec.crc = nvm_crc32((const uint8_t *)&rec, (uint32_t)offsetof(nvm_record_t, crc));

  if (nvm_find_free(nvm_addr[nvm_active], &free_addr) != 0)
  {
    /* Active sector is full: erase the other one (which only holds older
       records) and put the new record there first.  If this fails the old
       sector is still untouched and still the newest valid copy. */
    uint32_t other = 1U - nvm_active;

    rc = nvm_erase_sector(other);
    if (rc != 0)
    {
      return -3;
    }
    free_addr = nvm_addr[other];
    rc = nvm_program_record(free_addr, &rec);
    if (rc != 0)
    {
      return -4;
    }
    nvm_active = other;
  }
  else
  {
    rc = nvm_program_record(free_addr, &rec);
    if (rc != 0)
    {
      return -5;
    }
  }

  nvm_seq_cur = rec.seq;
  nvm_valid = 1U;
  nvm_current.dest_ip = rec.dest_ip;
  nvm_current.dest_port = rec.dest_port;
  nvm_current.flags = rec.flags;
  nvm_writes_count++;
  return 0;
}

int app_nvm_erase(void)
{
  for (uint32_t s = 0U; s < 2U; s++)
  {
    if (nvm_erase_sector(s) != 0)
    {
      return -1;
    }
  }
  nvm_defaults(&nvm_current);
  nvm_active = 0U;
  nvm_seq_cur = 0U;
  nvm_valid = 0U;
  return 0;
}

uint32_t app_nvm_active_sector(void)
{
  return nvm_active;
}

uint32_t app_nvm_seq(void)
{
  return nvm_seq_cur;
}

uint32_t app_nvm_writes(void)
{
  return nvm_writes_count;
}

uint32_t app_nvm_erases(void)
{
  return nvm_erases_count;
}

void app_nvm_report(void)
{
  con_printf("nvm: valid=%lu active=%lu (sector %lu @ 0x%08lx) seq=%lu\r\n",
             (unsigned long)nvm_valid,
             (unsigned long)nvm_active,
             (unsigned long)nvm_sector[nvm_active],
             (unsigned long)nvm_addr[nvm_active],
             (unsigned long)nvm_seq_cur);
  con_printf("nvm: dest=%lu.%lu.%lu.%lu:%lu flags=0x%lx\r\n",
             (unsigned long)((nvm_current.dest_ip >> 24) & 0xFFU),
             (unsigned long)((nvm_current.dest_ip >> 16) & 0xFFU),
             (unsigned long)((nvm_current.dest_ip >> 8) & 0xFFU),
             (unsigned long)(nvm_current.dest_ip & 0xFFU),
             (unsigned long)nvm_current.dest_port,
             (unsigned long)nvm_current.flags);
  con_printf("nvm: this-boot writes=%lu erases=%lu last_status=0x%lx\r\n",
             (unsigned long)nvm_writes_count,
             (unsigned long)nvm_erases_count,
             (unsigned long)nvm_last_status);
}
