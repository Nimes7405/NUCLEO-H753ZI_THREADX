# =============================================================================
#  NUCLEO-H753ZI Ethernet + NetXDuo + mbedTLS TLS server - Makefile
#
#    make            build build/tlsnode.elf + .bin
#    make OPT=-O0    build the debug variant for comparison
#    make flash      program via OpenOCD (ST-LINK-V3E on board)
#    make size       section sizes
#    make clean
#
#  ThreadX and NetXDuo are NOT in the STM32CubeH7 git repository; the
#  Cortex-M7 ports come from the STM32Cube H5 package, which ships them. The
#  ST Ethernet driver in that package drives the generic HAL_ETH API, which
#  the H7 HAL also provides, so it works unchanged on this part.
#
#    make CUBE_H5=/path/to/STM32Cube_FW_H5_Vx.y.z
# =============================================================================

TARGET   = tlsnode
BUILD    = build

# ---- toolchain ---------------------------------------------------------------
TOOLCHAIN ?= /opt/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/bin
PREFIX     = arm-none-eabi-
CC         = $(TOOLCHAIN)/$(PREFIX)gcc
OBJCOPY    = $(TOOLCHAIN)/$(PREFIX)objcopy
SIZE       = $(TOOLCHAIN)/$(PREFIX)size
NM         = $(TOOLCHAIN)/$(PREFIX)nm
OPENOCD   ?= /usr/local/bin/openocd

# ---- packages ----------------------------------------------------------------
CUBE_H7         ?= /mnt/study/mcu_fw/STM32CubeH7
CUBE_H5         ?= /mnt/study/mcu_fw/stm32CubeH5/STM32Cube_FW_H5_V1.7.0
HAL_DIR          = $(CUBE_H7)/Drivers/STM32H7xx_HAL_Driver
CMSIS_DEV_DIR    = $(CUBE_H7)/Drivers/CMSIS/Device/ST/STM32H7xx
CMSIS_CORE_DIR   = $(CUBE_H7)/Drivers/CMSIS
THREADX_DIR      = $(CUBE_H5)/Middlewares/ST/threadx
THREADX_PORT_DIR = $(THREADX_DIR)/ports/cortex_m7/gnu/src
THREADX_PORT_INC = $(THREADX_DIR)/ports/cortex_m7/gnu/inc
NETXDUO_DIR      = $(CUBE_H5)/Middlewares/ST/netxduo
NX_ETH_DIR       = $(NETXDUO_DIR)/common/drivers/ethernet
LAN8742_DIR      = $(CUBE_H5)/Drivers/BSP/Components/lan8742
MBEDTLS_DIR      = $(CUBE_H7)/Middlewares/Third_Party/mbedTLS

# ---- target MCU --------------------------------------------------------------
MCU   = cortex-m7
FPU   = -mfpu=fpv5-d16 -mfloat-abi=hard
DEFS  = -DSTM32H753xx -DUSE_HAL_DRIVER
DEFS += -DTX_INCLUDE_USER_DEFINE_FILE -DNX_INCLUDE_USER_DEFINE_FILE
DEFS += -DMBEDTLS_CONFIG_FILE='"mbedtls_config.h"'

CFLAGS  = -mcpu=$(MCU) $(FPU) -mthumb $(DEFS)
OPT     ?= -O2
CFLAGS += -Wall -Wextra -g3 $(OPT) -std=gnu11
CFLAGS += -ffunction-sections -fdata-sections -MMD -MP
CFLAGS += -ICore/Inc \
          -I$(HAL_DIR)/Inc \
          -I$(HAL_DIR)/Inc/Legacy \
          -I$(CMSIS_DEV_DIR)/Include \
          -I$(CMSIS_CORE_DIR)/Include \
          -I$(THREADX_DIR)/common/inc \
          -I$(THREADX_PORT_INC) \
          -I$(NETXDUO_DIR)/common/inc \
          -I$(NETXDUO_DIR)/ports/cortex_m7/gnu/inc \
          -I$(NX_ETH_DIR) \
          -I$(LAN8742_DIR) \
          -I$(MBEDTLS_DIR)/include

LDSCRIPT = STM32H753ZITX_FLASH.ld
LDFLAGS  = -mcpu=$(MCU) $(FPU) -mthumb -T$(LDSCRIPT)
LDFLAGS += -Wl,--gc-sections -Wl,-Map=$(BUILD)/$(TARGET).map
LDFLAGS += --specs=nano.specs --specs=nosys.specs

# ---- sources -----------------------------------------------------------------
# stm32h7xx_hal_msp.c is mandatory: without it the weak HAL_MspInit() stub wins
# and no peripheral clock is ever enabled.
HAL_SRCS = \
       $(HAL_DIR)/Src/stm32h7xx_hal.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_cortex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_dma.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_eth.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_eth_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_exti.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_flash.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_flash_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_cryp.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_cryp_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_gpio.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_hash.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_hash_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_pwr.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_pwr_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rcc.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rcc_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rng.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rng_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_tim.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_tim_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_uart.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_uart_ex.c

APP_SRCS = \
       Core/Src/main.c \
       Core/Src/app_cmd.c \
       Core/Src/app_console.c \
       Core/Src/app_eth.c \
       Core/Src/app_net.c \
       Core/Src/app_stacks.c \
       Core/Src/app_crypto.c \
       Core/Src/app_tls.c \
       Core/Src/app_dtls.c \
       Core/Src/hardware_rng.c \
       Core/Src/stm32h7xx_it.c \
       Core/Src/stm32h7xx_hal_msp.c \
       Core/Src/stm32h7xx_hal_timebase_tim.c \
       Core/Src/system_stm32h7xx.c

# mbedTLS 2.16.2 from the H7 package, with the ST CRYP/HASH alt drivers
# (aes_alt.c etc.) replacing the software implementations.
APP_SRCS += \
       Core/Src/aes_alt.c \
       Core/Src/ccm_alt.c \
       Core/Src/md5_alt.c \
       Core/Src/sha1_alt.c \
       Core/Src/sha256_alt.c \
       Core/Src/cryp_stm32.c \
       Core/Src/hash_stm32.c

MBEDTLS_SRCS = $(wildcard $(MBEDTLS_DIR)/library/*.c)

THREADX_SRCS = $(wildcard $(THREADX_DIR)/common/src/*.c)
THREADX_ASM  = Core/Src/tx_initialize_low_level.S \
       $(THREADX_PORT_DIR)/tx_misra.S \
       $(THREADX_PORT_DIR)/tx_thread_context_restore.S \
       $(THREADX_PORT_DIR)/tx_thread_context_save.S \
       $(THREADX_PORT_DIR)/tx_thread_interrupt_control.S \
       $(THREADX_PORT_DIR)/tx_thread_interrupt_disable.S \
       $(THREADX_PORT_DIR)/tx_thread_interrupt_restore.S \
       $(THREADX_PORT_DIR)/tx_thread_schedule.S \
       $(THREADX_PORT_DIR)/tx_thread_stack_build.S \
       $(THREADX_PORT_DIR)/tx_thread_system_return.S \
       $(THREADX_PORT_DIR)/tx_timer_interrupt.S

# NetXDuo core plus the ST Ethernet driver and the LAN8742 PHY driver. Both
# come from the H5 package: the H7 repository ships no NetXDuo at all, and the
# ST driver talks to the generic HAL_ETH API, which the H7 HAL also provides.
NETXDUO_SRCS = $(wildcard $(NETXDUO_DIR)/common/src/*.c)
NETXDUO_SRCS += $(NX_ETH_DIR)/nx_stm32_eth_driver.c
NETXDUO_SRCS += $(NX_ETH_DIR)/lan8742/nx_stm32_phy_driver.c
NETXDUO_SRCS += $(LAN8742_DIR)/lan8742.c

ASM_SRCS = startup/startup_stm32h753xx.s $(THREADX_ASM)

OBJS  = $(patsubst %.c,$(BUILD)/%.o,$(HAL_SRCS) $(APP_SRCS) $(THREADX_SRCS) $(NETXDUO_SRCS) $(MBEDTLS_SRCS))
OBJS += $(patsubst %.S,$(BUILD)/%.o,$(THREADX_ASM))
OBJS += $(BUILD)/startup/startup_stm32h753xx.o
DEPS  = $(OBJS:.o=.d)

vpath %.c Core/Src $(HAL_DIR)/Src $(THREADX_DIR)/common/src

all: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).bin

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -x assembler-with-cpp -c $< -o $@

$(BUILD)/startup/%.o: startup/%.s
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -x assembler-with-cpp -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OBJS) $(LDSCRIPT)
	$(CC) $(LDFLAGS) $(OBJS) -lc -lm -o $@
	$(SIZE) $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

flash: $(BUILD)/$(TARGET).elf
	$(OPENOCD) -f openocd/st_nucleo_h7.cfg \
	  -c "reset_config srst_only connect_assert_srst; adapter speed 50; program $< verify reset exit"

size: $(BUILD)/$(TARGET).elf
	$(SIZE) $<

symbols: $(BUILD)/$(TARGET).elf
	@echo "HAL_MspInit must be 'T'; _tx_initialize_low_level must be present:"
	@$(NM) $< | grep -E " (HAL_MspInit|_tx_initialize_low_level|tx_kernel_enter|_tx_timer_interrupt)$$" || true

clean:
	rm -rf $(BUILD)

-include $(DEPS)

.PHONY: all flash size symbols clean
