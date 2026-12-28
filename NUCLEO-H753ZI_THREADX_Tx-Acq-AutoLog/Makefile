# =============================================================================
#  NUCLEO-H753ZI ThreadX Tx-Acq-AutoLog Makefile
#
#  Tx-Acq-FileLog plus the USER-button one-hour automatic logger:
#    make            build build/acq_autolog.elf + .bin
#    make flash      program via OpenOCD (ST-LINK-V3E on board)
#    make size       section sizes
#    make clean
#
#  ThreadX/FileX/LevelX/USBX are NOT in the STM32CubeH7 git repository; the
#  Cortex-M7 ports come from the STM32Cube H5 package, which ships them.
#    make CUBE_H5=/path/to/STM32Cube_FW_H5_Vx.y.z
# =============================================================================

TARGET   = acq_autolog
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
FILEX_DIR        = $(CUBE_H5)/Middlewares/ST/filex
LEVELX_DIR       = $(CUBE_H5)/Middlewares/ST/levelx
USBX_DIR         = $(CUBE_H5)/Middlewares/ST/usbx
THREADX_PORT_DIR = $(THREADX_DIR)/ports/cortex_m7/gnu/src
THREADX_PORT_INC = $(THREADX_DIR)/ports/cortex_m7/gnu/inc

# ---- target MCU --------------------------------------------------------------
MCU   = cortex-m7
FPU   = -mfpu=fpv5-d16 -mfloat-abi=hard
DEFS  = -DSTM32H753xx -DUSE_HAL_DRIVER
DEFS += -DTX_INCLUDE_USER_DEFINE_FILE -DUX_INCLUDE_USER_DEFINE_FILE

CFLAGS  = -mcpu=$(MCU) $(FPU) -mthumb $(DEFS)
CFLAGS += -Wall -Wextra -g3 -O0 -std=gnu11
CFLAGS += -ffunction-sections -fdata-sections -MMD -MP
CFLAGS += -ICore/Inc \
          -I$(HAL_DIR)/Inc \
          -I$(HAL_DIR)/Inc/Legacy \
          -I$(CMSIS_DEV_DIR)/Include \
          -I$(CMSIS_CORE_DIR)/Include \
          -I$(THREADX_DIR)/common/inc \
          -I$(THREADX_PORT_INC) \
          -I$(FILEX_DIR)/common/inc \
          -I$(FILEX_DIR)/ports/generic/inc \
          -I$(LEVELX_DIR)/common/inc \
          -I$(USBX_DIR)/common/core/inc \
          -I$(USBX_DIR)/ports/generic/inc \
          -I$(USBX_DIR)/common/usbx_device_classes/inc \
          -I$(USBX_DIR)/common/usbx_stm32_device_controllers

LDSCRIPT = STM32H753ZITX_FLASH.ld
LDFLAGS  = -mcpu=$(MCU) $(FPU) -mthumb -T$(LDSCRIPT)
LDFLAGS += -Wl,--gc-sections -Wl,-Map=$(BUILD)/$(TARGET).map
LDFLAGS += --specs=nano.specs --specs=nosys.specs

# ---- sources -----------------------------------------------------------------
# stm32h7xx_hal_msp.c is mandatory: without it the weak HAL_MspInit() stub wins
# and no peripheral clock is ever enabled.
HAL_SRCS = \
       $(HAL_DIR)/Src/stm32h7xx_hal.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_adc.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_adc_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_dac.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_dac_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_cortex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_dma.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_exti.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_flash.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_flash_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_gpio.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_pwr.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_pwr_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_spi.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rtc.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rtc_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_iwdg.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_pcd.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_pcd_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_ll_usb.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rcc.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_rcc_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_tim.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_tim_ex.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_uart.c \
       $(HAL_DIR)/Src/stm32h7xx_hal_uart_ex.c

APP_SRCS = \
       Core/Src/main.c \
       Core/Src/app_log.c \
       Core/Src/app_autolog.c \
       Core/Src/app_acq.c \
       Core/Src/app_fxdisk.c \
       Core/Src/app_sdspi.c \
       Core/Src/app_fxsd.c \
       Core/Src/app_rtc.c \
       Core/Src/app_watchdog.c \
       Core/Src/app_stacks.c \
       Core/Src/app_usb.c \
       Core/Src/app_msc.c \
       Core/Src/app_media.c \
       Core/Src/stm32h7xx_it.c \
       Core/Src/stm32h7xx_hal_msp.c \
       Core/Src/stm32h7xx_hal_timebase_tim.c \
       Core/Src/system_stm32h7xx.c

THREADX_SRCS = $(wildcard $(THREADX_DIR)/common/src/*.c)
FILEX_SRCS   = $(wildcard $(FILEX_DIR)/common/src/*.c)
LEVELX_SRCS  = $(filter-out %/lx_nor_flash_simulator.c, $(wildcard $(LEVELX_DIR)/common/src/lx_nor_flash_*.c))
# USBX device side: core, the CDC-ACM class and the STM32 device controller.
USBX_SRCS    = $(wildcard $(USBX_DIR)/common/core/src/*.c) \
       $(wildcard $(USBX_DIR)/common/usbx_device_classes/src/ux_device_class_cdc_acm*.c) \
       $(wildcard $(USBX_DIR)/common/usbx_device_classes/src/ux_device_class_storage*.c) \
       $(wildcard $(USBX_DIR)/common/usbx_stm32_device_controllers/*.c)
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

ASM_SRCS = startup/startup_stm32h753xx.s $(THREADX_ASM)

OBJS  = $(patsubst %.c,$(BUILD)/%.o,$(HAL_SRCS) $(APP_SRCS) $(THREADX_SRCS) $(FILEX_SRCS) $(LEVELX_SRCS) $(USBX_SRCS))
OBJS += $(patsubst %.S,$(BUILD)/%.o,$(THREADX_ASM))
OBJS += $(BUILD)/startup/startup_stm32h753xx.o
DEPS  = $(OBJS:.o=.d)

vpath %.c Core/Src $(HAL_DIR)/Src $(THREADX_DIR)/common/src $(FILEX_DIR)/common/src $(LEVELX_DIR)/common/src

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
