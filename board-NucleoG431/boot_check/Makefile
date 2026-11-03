# Makefile for the limb-bus boot-check stub (NUCLEO-G431KB).
# See limb_board/SMA_Limb_Bus_Firmware_Update.md §4. Standalone build:
# links against nothing from HAL/Robot/TimbreOS and lives in its own flash
# region (pages 0-1), so it is not part of the app's Makefile.
#
#   make        -- build boot_check.elf/.bin
#   make flash  -- build and flash via openocd/ST-Link (does not touch
#                  UPDATE_META/APP_LOWER/APP_UPPER -- see ../STM32G431KB_APP.ld)
#
# `make flash` in the parent directory flashes this together with the app.

TOOLCHAIN := /Applications/STM32CubeIDE.app/Contents/Eclipse/plugins/com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.14.3.rel1.macosaarch64_1.0.0.202602081740/tools/bin
CC      := $(TOOLCHAIN)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN)/arm-none-eabi-objcopy
SIZE    := $(TOOLCHAIN)/arm-none-eabi-size

STLINK_SERIAL := 003100403335511935383531

CMSIS_DEVICE_INC := ../Drivers/CMSIS/Device/ST/STM32G4xx/Include
CMSIS_CORE_INC   := ../Drivers/CMSIS/Include

CPU := -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard
CFLAGS := $(CPU) -std=gnu11 -Os -g3 -Wall -DSTM32G431xx \
          -I$(CMSIS_DEVICE_INC) -I$(CMSIS_CORE_INC) \
          -ffunction-sections -fdata-sections --specs=nano.specs
LDFLAGS := $(CPU) -T boot_check.ld -Wl,--gc-sections --specs=nano.specs \
           -Wl,-Map=boot_check.map

OBJS := startup_stm32g431xx.o main.o

all: boot_check.elf boot_check.bin
	$(SIZE) boot_check.elf

boot_check.elf: $(OBJS) boot_check.ld
	$(CC) $(LDFLAGS) $(OBJS) -o $@

boot_check.bin: boot_check.elf
	$(OBJCOPY) -O binary $< $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

%.o: %.s
	$(CC) $(CPU) -x assembler-with-cpp -c $< -o $@

flash: boot_check.elf
	/opt/homebrew/bin/openocd -f interface/stlink.cfg -c "adapter serial $(STLINK_SERIAL)" \
		-f target/stm32g4x.cfg -c "program boot_check.elf verify reset exit"

clean:
	rm -f *.o *.elf *.bin *.map

.PHONY: all flash clean
