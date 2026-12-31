/**
  ******************************************************************************
  * @file    Core/Src/app_eth.c
  * @brief   Ethernet MAC + PHY bring-up on NUCLEO-H753ZI (RMII, LAN8742A).
  *
  *   Stage 1 of the NetXDuo work: nothing above the MAC yet. The sequence is
  *   deliberately ordered so the failure point is obvious:
  *
  *     1. HAL_ETH_Init()  - RMII pins, clocks, MAC, DMA descriptors
  *     2. MDIO scan       - a PHY that answers on the bus (address + ID)
  *     3. BSR read        - link up? speed? duplex?
  *
  *   Steps 2 and 3 are plain register reads over MDIO and do not need the
  *   stack, so this file can be flashed and exercised on its own.
  ******************************************************************************
  */

#include "app_eth.h"
#include "main.h"
#include "tx_api.h"

#include <string.h>

ETH_HandleTypeDef heth;

volatile uint32_t eth_irq_count;

uint32_t app_eth_tx_buffers_in_use(void)
{
  return HAL_ETH_GetTxBuffersNumber(&heth);
}

static TX_MUTEX eth_phy_mutex;
static uint32_t eth_phy_mutex_ready;

void app_eth_thread_init(void)
{
  if (tx_mutex_create(&eth_phy_mutex, "eth-phy", TX_INHERIT) == TX_SUCCESS)
  {
    eth_phy_mutex_ready = 1U;
  }
}

static void eth_phy_lock(void)
{
  if (eth_phy_mutex_ready != 0U)
  {
    (void)tx_mutex_get(&eth_phy_mutex, TX_WAIT_FOREVER);
  }
}

static void eth_phy_unlock(void)
{
  if (eth_phy_mutex_ready != 0U)
  {
    (void)tx_mutex_put(&eth_phy_mutex);
  }
}

#define ETH_RX_BUFF_LEN   1536U

/* SMI registers, IEEE 802.3 standard ones. */
#define PHY_REG_BCR       0U
#define PHY_REG_BSR       1U
#define PHY_REG_PHYID1    2U
#define PHY_REG_PHYID2    3U

/* Descriptors live in AXI SRAM, inside the non-cacheable MPU region set up in
   main.c, so the DMA and the CPU always agree on their contents. The count
   comes from ETH_RX_DESC_CNT / ETH_TX_DESC_CNT in stm32h7xx_hal_conf.h - the
   HAL builds its ring with exactly that many descriptors. */
static ETH_DMADescTypeDef eth_rx_desc[ETH_RX_DESC_CNT] __attribute__((aligned(4)));
static ETH_DMADescTypeDef eth_tx_desc[ETH_TX_DESC_CNT] __attribute__((aligned(4)));

/* Locally administered MAC (second nibble 2). */
static uint8_t eth_mac[6] = {0x02U, 0x00U, 0x00U, 0x75U, 0x3AU, 0x01U};

static uint32_t eth_phy_addr = 0xFFFFFFFFU;
static uint32_t eth_phy_id1;
static uint32_t eth_phy_id2;
static uint32_t eth_phy_bcr;
static uint32_t eth_phy_bsr;
static int      eth_ready;

void HAL_ETH_MspInit(ETH_HandleTypeDef *p)
{
  GPIO_InitTypeDef gpio = {0};

  if (p->Instance != ETH)
  {
    return;
  }

  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();
  __HAL_RCC_GPIOC_CLK_ENABLE();
  __HAL_RCC_GPIOG_CLK_ENABLE();

  /*
      RMII_REF_CLK  PA1      RMII_MDIO   PA2      RMII_CRS_DV  PA7
      RMII_MDC      PC1      RMII_RXD0   PC4      RMII_RXD1    PC5
      RMII_RXER     PG2      RMII_TX_EN  PG11     RMII_TXD0    PG13
      RMII_TXD1     PB13
   */
  gpio.Mode      = GPIO_MODE_AF_PP;
  gpio.Pull      = GPIO_NOPULL;
  gpio.Speed     = GPIO_SPEED_FREQ_HIGH;
  gpio.Alternate = GPIO_AF11_ETH;

  gpio.Pin = GPIO_PIN_1 | GPIO_PIN_2 | GPIO_PIN_7;
  HAL_GPIO_Init(GPIOA, &gpio);
  gpio.Pin = GPIO_PIN_13;
  HAL_GPIO_Init(GPIOB, &gpio);
  gpio.Pin = GPIO_PIN_1 | GPIO_PIN_4 | GPIO_PIN_5;
  HAL_GPIO_Init(GPIOC, &gpio);
  gpio.Pin = GPIO_PIN_2 | GPIO_PIN_11 | GPIO_PIN_13;
  HAL_GPIO_Init(GPIOG, &gpio);

  __HAL_RCC_ETH1MAC_CLK_ENABLE();
  __HAL_RCC_ETH1TX_CLK_ENABLE();
  __HAL_RCC_ETH1RX_CLK_ENABLE();

  /* ThreadX keeps NVIC level 15 for PendSV, so nothing of ours may sit there
     (an interrupt at that level is only serviced once per ThreadX tick). */
  HAL_NVIC_SetPriority(ETH_IRQn, 6U, 0U);
  HAL_NVIC_EnableIRQ(ETH_IRQn);
}

int app_eth_init(void)
{
  heth.Instance                    = ETH;
  heth.Init.MACAddr                = eth_mac;
  heth.Init.MediaInterface         = HAL_ETH_RMII_MODE;
  heth.Init.RxDesc                 = eth_rx_desc;
  heth.Init.TxDesc                 = eth_tx_desc;
  heth.Init.RxBuffLen              = ETH_RX_BUFF_LEN;

  if (HAL_ETH_Init(&heth) != HAL_OK)
  {
    return -1;
  }

  /* Find the PHY: probe 0..31 like the reference driver does. Reading a reg
     that nobody drives returns 0xFFFF, which is how an empty slot looks. */
  eth_phy_addr = 0xFFFFFFFFU;
  for (uint32_t a = 0U; a < 32U; a++)
  {
    uint32_t id1 = 0U;
    uint32_t id2 = 0U;

    if (HAL_ETH_ReadPHYRegister(&heth, a, PHY_REG_PHYID1, &id1) != HAL_OK)
    {
      continue;
    }
    if (HAL_ETH_ReadPHYRegister(&heth, a, PHY_REG_PHYID2, &id2) != HAL_OK)
    {
      continue;
    }
    if ((id1 == 0xFFFFU) || (id2 == 0xFFFFU))
    {
      continue;
    }
    eth_phy_addr = a;
    eth_phy_id1 = id1;
    eth_phy_id2 = id2;
    break;
  }

  if (eth_phy_addr == 0xFFFFFFFFU)
  {
    return -2;
  }

  (void)HAL_ETH_ReadPHYRegister(&heth, eth_phy_addr, PHY_REG_BCR, &eth_phy_bcr);
  (void)HAL_ETH_ReadPHYRegister(&heth, eth_phy_addr, PHY_REG_BSR, &eth_phy_bsr);

  eth_ready = 1;
  return 0;
}

static int phy_link_up(void)
{
  if (eth_ready == 0)
  {
    return 0;
  }
  if (HAL_ETH_ReadPHYRegister(&heth, eth_phy_addr, PHY_REG_BSR, &eth_phy_bsr) != HAL_OK)
  {
    return 0;
  }
  /* BSR bit 2 is a latching "link down since last read" flag: read it twice
     and only the second read shows the current state. */
  return ((eth_phy_bsr & (1UL << 2)) != 0U) ? 1 : 0;
}

int app_eth_link_up(void)
{
  int up;

  eth_phy_lock();
  (void)phy_link_up();
  up = ((eth_phy_bsr & (1UL << 2)) != 0U) ? 1 : 0;
  eth_phy_unlock();
  return up;
}

void app_eth_mac(uint8_t mac[6])
{
  memcpy(mac, eth_mac, 6U);
}

int app_eth_phy_power(int down)
{
  uint32_t bcr = 0U;

  if ((eth_ready == 0) || (eth_phy_addr == 0xFFFFFFFFU))
  {
    return -1;
  }
  eth_phy_lock();
  if (HAL_ETH_ReadPHYRegister(&heth, eth_phy_addr, PHY_REG_BCR, &bcr) != HAL_OK)
  {
    eth_phy_unlock();
    return -2;
  }
  if (down != 0)
  {
    bcr |= (1UL << 11);       /* BMCR power down */
  }
  else
  {
    bcr &= ~(1UL << 11);
  }
  if (HAL_ETH_WritePHYRegister(&heth, eth_phy_addr, PHY_REG_BCR, bcr) != HAL_OK)
  {
    eth_phy_unlock();
    return -3;
  }
  eth_phy_unlock();
  return 0;
}

void app_eth_report(void)
{
  if (eth_ready == 0)
  {
    con_printf("eth: not initialised\r\n");
    return;
  }
  eth_phy_lock();
  (void)HAL_ETH_ReadPHYRegister(&heth, eth_phy_addr, PHY_REG_BCR, &eth_phy_bcr);
  (void)HAL_ETH_ReadPHYRegister(&heth, eth_phy_addr, PHY_REG_BSR, &eth_phy_bsr);

  con_printf("eth: phy_addr=%lu id=0x%04lx%04lx bcr=0x%04lx bsr=0x%04lx\r\n",
             (unsigned long)eth_phy_addr,
             (unsigned long)eth_phy_id1, (unsigned long)eth_phy_id2,
             (unsigned long)eth_phy_bcr, (unsigned long)eth_phy_bsr);

  const char *speed = "?";
  if ((eth_phy_bsr & (1UL << 1)) != 0U)   /* 100BASE-TX: bits 10/11 or 6/9 */
  {
    speed = "10M";
  }
  /* BSR bit 11: 100BASE-TX full duplex, bit 10: 100BASE-TX half duplex. */
  if ((eth_phy_bsr & (3UL << 10)) != 0U)
  {
    speed = ((eth_phy_bsr & (1UL << 11)) != 0U) ? "100M-full" : "100M-half";
  }
  else if ((eth_phy_bsr & (3UL << 13)) != 0U)
  {
    speed = ((eth_phy_bsr & (1UL << 14)) != 0U) ? "10M-full" : "10M-half";
  }
  con_printf("eth: link=%s autoneg=%s speed=%s\r\n",
             ((eth_phy_bsr & (1UL << 2)) != 0U) ? "up" : "down",
             ((eth_phy_bsr & (1UL << 5)) != 0U) ? "complete" : "pending",
             speed);
  eth_phy_unlock();
}
