# Makefile for the NUCLEO-G431KB limb-bus node application.
#
#   make              build build/NucleoG431.elf and the header-patched .bin
#   make flash        erase UPDATE_META, then program boot stub + app over the
#                     G431's own ST-LINK (never the other Nucleo's)
#   make flash-app    app only (boot stub already in place)
#   make size         section sizes against the 60 KB slot / 32 KB RAM
#   make clean
#
# Flash map and RAM budget: STM32G431KB_APP.ld. The boot stub (boot_check/)
# has its own Makefile and is built by `make flash`.
#
# Toolchain: CubeIDE's bundled arm-none-eabi-gcc (homebrew's lacks the newlib
# headers on this machine).

TOOLCHAIN := /Applications/STM32CubeIDE.app/Contents/Eclipse/plugins/com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.14.3.rel1.macosaarch64_1.0.0.202602081740/tools/bin
CC      := $(TOOLCHAIN)/arm-none-eabi-gcc
OBJCOPY := $(TOOLCHAIN)/arm-none-eabi-objcopy
SIZE    := $(TOOLCHAIN)/arm-none-eabi-size

OPENOCD := /opt/homebrew/bin/openocd
# The G431's ST-LINK V3. The other Nucleo (F446) is wired to the NanoR4 on
# the bench; flashing the wrong probe would trash a running test.
STLINK_SERIAL := 003100403335511935383531
OPENOCD_CMD := $(OPENOCD) -f interface/stlink.cfg -c "adapter serial $(STLINK_SERIAL)" -f target/stm32g4x.cfg

ROOT := ..
TIMBREOS := $(ROOT)/TimbreOS
LIMB := $(ROOT)/Robot/io/limb_bus
CANARY := $(ROOT)/Robot/diagnostics/canary

BUILD := build
TARGET := NucleoG431

SRCS := \
  Core/main.c Core/board_init.c Core/stm32g4xx_it.c Core/system_stm32g4xx.c \
  Core/startup_stm32g431xx.s \
  Board/cli_uart2.c Board/limb_uart_usart1.c Board/limb_update_flash.c \
  Board/g431_glue.c Board/help.c Board/wordlist.c Board/build_timestamp.c \
  $(TIMBREOS)/byteq.c $(TIMBREOS)/cli.c $(TIMBREOS)/clocks.c $(TIMBREOS)/dictionary.c \
  $(TIMBREOS)/printers.c $(TIMBREOS)/queue.c $(TIMBREOS)/tea.c $(TIMBREOS)/timeout.c \
  $(TIMBREOS)/valueTransfer.c \
  $(LIMB)/limb_bus.c $(LIMB)/limb_bus_node.c $(LIMB)/limb_bus_update_header.c \
  $(LIMB)/limb_bus_update_receiver.c \
  $(CANARY)/canary.c

INCS := -ICore -IBoard \
  -IDrivers/CMSIS/Device/ST/STM32G4xx/Include -IDrivers/CMSIS/Include \
  -IDrivers/STM32G4xx_HAL_Driver/Inc \
  -I$(TIMBREOS) -I$(LIMB) -I$(CANARY)

# The vector table sits at the start of APP_LOWER (0x08001800), not flash
# base: system_stm32g4xx.c writes it to SCB->VTOR. Must match the .ld.
CPU := -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard

# Link options. Defaults are the direct 3.3 V wire at 1 Mbaud. For the analog current-pulse
# bus (bring-up Stage 2) build the node with
#     make LIMB_ANALOG=1 LIMB_UART_BAUD=250000 flash-app
# LIMB_ANALOG=1 inverts USART1 TX (the NPN sink conducts on a HIGH pin; LIMB_TXINV=0 overrides
# that, for a direct PA9 -> controller D12 wire) and drops PA10's pull-up. The controller must be built at the same baud (board-NanoR4, -DLIMB_UART_BAUD=250000U).
LIMB_UART_BAUD ?= 1000000
LIMB_ANALOG ?= 0
LIMB_TXINV ?= $(LIMB_ANALOG)
OPTS := -DLIMB_UART_BAUD=$(LIMB_UART_BAUD)U -DLIMB_ANALOG=$(LIMB_ANALOG) -DLIMB_TXINV=$(LIMB_TXINV)
# Changing an option must rebuild: objects depend on a stamp that is rewritten only when
# the options differ from the last build.
OPTS_STAMP := $(BUILD)/opts.stamp
$(shell mkdir -p $(BUILD); echo '$(OPTS)' | cmp -s - $(OPTS_STAMP) || echo '$(OPTS)' > $(OPTS_STAMP))

CFLAGS := $(CPU) -std=gnu11 -Os -g3 -Wall -ffunction-sections -fdata-sections \
  -DSTM32G431xx -DUSER_VECT_TAB_ADDRESS -DVECT_TAB_OFFSET=0x1800U $(OPTS) $(INCS) \
  --specs=nano.specs -MMD -MP
LDFLAGS := $(CPU) -T STM32G431KB_APP.ld -Wl,--gc-sections --specs=nano.specs \
  --specs=nosys.specs -Wl,-Map=$(BUILD)/$(TARGET).map -Wl,--print-memory-usage

OBJS := $(patsubst %.s,$(BUILD)/%.o,$(patsubst %.c,$(BUILD)/%.o,$(SRCS)))
OBJS := $(subst $(BUILD)/../,$(BUILD)/up/,$(OBJS))
.DEFAULT_GOAL := all
$(OBJS): $(OPTS_STAMP)

all: $(BUILD)/$(TARGET)_patched.bin
	@$(SIZE) $(BUILD)/$(TARGET).elf

# Generated sources are rebuilt every time so the banner shows the real
# build time (see ../CLAUDE.md, "Build timestamp").
.PHONY: gen
gen:
	python3 $(TIMBREOS)/WordLists/parsewords.py Board/g431words.txt > /dev/null
	python3 $(TIMBREOS)/gen_build_timestamp.py Board/build_timestamp.c > /dev/null

$(BUILD)/$(TARGET).elf: gen $(OBJS) STM32G431KB_APP.ld
	$(CC) $(LDFLAGS) $(OBJS) -Wl,--start-group -lc -lm -Wl,--end-group -o $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

# Fill in the app header's magic/size/crc32 (see the .ld and
# limb_board/SMA_Limb_Bus_Firmware_Update.md §2). This patched image is what
# gets flashed and what a firmware update must send.
$(BUILD)/$(TARGET)_patched.bin: $(BUILD)/$(TARGET).bin
	python3 $(ROOT)/limb_board/patch_limb_app_header.py $< $@

# Sources outside this directory (../TimbreOS, ../Robot) object under build/up/.
$(BUILD)/up/%.o: $(ROOT)/%.c
	@mkdir -p $(dir $@)
	@echo CC $<
	@$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	@echo CC $<
	@$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.s
	@mkdir -p $(dir $@)
	@echo AS $<
	@$(CC) $(CPU) -x assembler-with-cpp -c $< -o $@

size: $(BUILD)/$(TARGET).elf
	$(SIZE) $<

# UPDATE_META is page 2. Always clear it before programming: a pending record
# makes the boot stub copy whatever is staged in APP_UPPER over the app on the
# next reset.
flash: $(BUILD)/$(TARGET)_patched.bin
	$(MAKE) -C boot_check
	$(OPENOCD_CMD) -c "init; reset halt; flash erase_sector 0 2 2; \
	  program boot_check/boot_check.elf verify; \
	  program $(BUILD)/$(TARGET)_patched.bin 0x08001800 verify; \
	  reset run; exit"

flash-app: $(BUILD)/$(TARGET)_patched.bin
	$(OPENOCD_CMD) -c "init; reset halt; flash erase_sector 0 2 2; \
	  program $(BUILD)/$(TARGET)_patched.bin 0x08001800 verify; \
	  reset run; exit"

clean:
	rm -rf $(BUILD)
	$(MAKE) -C boot_check clean

.PHONY: all size flash flash-app clean

-include $(OBJS:.o=.d)
