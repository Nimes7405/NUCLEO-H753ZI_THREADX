# =============================================================================
#  NUCLEO-H753ZI CRYP/HASH/RNG probe - bare-metal Makefile (HAL)
#
#    make            build build/cryp_probe.elf + .bin
#    make OPT=-O0    build the debug variant for comparison
#    make flash      program via OpenOCD (ST-LINK-V3E on board)
#    make size       section sizes
#    make clean
#
#  Override the Cube package location if needed:
#    make CUBE=/path/to/STM32CubeH7
# =============================================================================

TARGET   = cryp_probe
BUILD    = build

# ---- toolchain ---------------------------------------------------------------
TOOLCHAIN ?= /opt/arm-gnu-toolchain-15.2.rel1-x86_64-arm-none-eabi/bin
PREFIX     = arm-none-eabi-
CC         = $(TOOLCHAIN)/$(PREFIX)gcc
OBJCOPY    = $(TOOLCHAIN)/$(PREFIX)objcopy
SIZE       = $(TOOLCHAIN)/$(PREFIX)size
NM         = $(TOOLCHAIN)/$(PREFIX)nm
OPENOCD   ?= /usr/local/bin/openocd

# ---- STM32CubeH7 package -----------------------------------------------------
CUBE            ?= /mnt/study/mcu_fw/STM32CubeH7
HAL_DIR          = $(CUBE)/Drivers/STM32H7xx_HAL_Driver
CMSIS_DEV_DIR    = $(CUBE)/Drivers/CMSIS/Device/ST/STM32H7xx
CMSIS_CORE_DIR   = $(CUBE)/Drivers/CMSIS

# ---- target MCU --------------------------------------------------------------
MCU   = cortex-m7
FPU   = -mfpu=fpv5-d16 -mfloat-abi=hard
DEFS  = -DSTM32H753xx -DUSE_HAL_DRIVER

# Measurement build: -O2, same as the route 1 P4 baseline, so the HAL driver
# overhead measured here is the one a ThreadX build would see.
OPT     ?= -O2

# Build identity printed in the report header. A dirty tree (modified or
# untracked files in this directory) gets a -dirty suffix.
GIT_HASH := $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)
GIT_DIRTY := $(shell test -z "$$(git status --porcelain -- . 2>/dev/null)" || echo -dirty)
DEFS   += -DPROBE_GIT=\"$(GIT_HASH)$(GIT_DIRTY)\" -DPROBE_OPT=\"$(OPT)\"

CFLAGS  = -mcpu=$(MCU) $(FPU) -mthumb $(DEFS)
CFLAGS += -Wall -Wextra -g3 $(OPT) -std=gnu11
CFLAGS += -ffunction-sections -fdata-sections
CFLAGS += -ICore/Inc \
          -I$(HAL_DIR)/Inc \
          -I$(HAL_DIR)/Inc/Legacy \
          -I$(CMSIS_DEV_DIR)/Include \
          -I$(CMSIS_CORE_DIR)/Include

LDSCRIPT = STM32H753ZITX_FLASH.ld
LDFLAGS  = -mcpu=$(MCU) $(FPU) -mthumb -T$(LDSCRIPT)
LDFLAGS += -Wl,--gc-sections -Wl,-Map=$(BUILD)/$(TARGET).map
LDFLAGS += --specs=nano.specs --specs=nosys.specs

# ---- sources -----------------------------------------------------------------
# NOTE: stm32h7xx_hal_msp.c is mandatory - without it the weak HAL_MspInit()
# stub wins and no peripheral clock is ever enabled.
# hal_rcc_ex.c carries HAL_RCCEx_PeriphCLKConfig() (RNG kernel clock select).
SRCS = Core/Src/main.c \
       Core/Src/stm32h7xx_it.c \
       Core/Src/stm32h7xx_hal_msp.c \
       Core/Src/system_stm32h7xx.c \
       $(HAL_DIR)/Src/stm32h7xx_hal.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_cortex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_cryp.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_cryp_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_dma.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_flash.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_flash_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_gpio.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_hash.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_hash_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_pwr.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_pwr_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rcc.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rcc_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rng.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rng_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_uart.c

ASM_SRCS = startup/startup_stm32h753xx.s

OBJS  = $(addprefix $(BUILD)/,$(notdir $(SRCS:.c=.o)))
OBJS += $(addprefix $(BUILD)/,$(notdir $(ASM_SRCS:.s=.o)))

vpath %.c Core/Src $(HAL_DIR)/Src
vpath %.s startup

# ---- rules -------------------------------------------------------------------
all: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).bin

$(BUILD):
	@mkdir -p $@

$(BUILD)/%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.s | $(BUILD)
	$(CC) $(CFLAGS) -x assembler-with-cpp -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OBJS) $(LDSCRIPT)
	$(CC) $(LDFLAGS) $(OBJS) -o $@
	$(SIZE) $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

flash: $(BUILD)/$(TARGET).elf
	$(OPENOCD) -f openocd/st_nucleo_h7.cfg \
	  -c "reset_config srst_only connect_assert_srst; adapter speed 50; program $< verify reset exit"

size: $(BUILD)/$(TARGET).elf
	$(SIZE) $<

clean:
	rm -rf $(BUILD)

.PHONY: all flash size clean
