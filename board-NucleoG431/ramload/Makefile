# RAM mini-loader for the NUCLEO-G431KB / limb node (stage 2 of the bus loader).
#   make                 build ramload.bin for the limb bus (USART1, 100 kbaud, analog TX polarity)
#   make STUB_USART=2 STUB_TXINV=0 STUB_BAUD=115200 OUT=ramload_vcp   bench build on the ST-LINK VCP
TOOLCHAIN := /Applications/STM32CubeIDE.app/Contents/Eclipse/plugins/com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.14.3.rel1.macosaarch64_1.0.0.202602081740/tools/bin
CC := $(TOOLCHAIN)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN)/arm-none-eabi-objcopy
SIZE := $(TOOLCHAIN)/arm-none-eabi-size
STUB_USART ?= 1
STUB_BAUD ?= 100000
STUB_TXINV ?= 1
OUT ?= ramload
CFLAGS := -mcpu=cortex-m4 -mthumb -Os -Wall -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns \
  -DSTM32G431xx -DSTUB_USART=$(STUB_USART) -DSTUB_BAUD=$(STUB_BAUD)U -DSTUB_TXINV=$(STUB_TXINV) $(EXTRA) \
  -I../Drivers/CMSIS/Device/ST/STM32G4xx/Include -I../Drivers/CMSIS/Include
all: $(OUT).bin
$(OUT).elf: ramload.c ramload.ld ../../Robot/io/stm_loader/ramload_proto.h
	$(CC) $(CFLAGS) -nostdlib -T ramload.ld -Wl,--gc-sections ramload.c -o $@
$(OUT).bin: $(OUT).elf
	$(OBJCOPY) -O binary $< $@
	$(SIZE) $<
clean:
	rm -f *.elf *.bin
