// Board/limb_update_flash.h — board-local flash hooks satisfying
// Robot/io/limb_bus/limb_bus_update_receiver.h's limb_bus_update_hw_t, plus
// the init call that wires the receiver to this board's APP_UPPER/UPDATE_META
// addresses (STM32G431KB_APP.ld's header comment has the authoritative map).
// See limb_board/SMA_Limb_Bus_Firmware_Update.md.

#ifndef BOARD_LIMB_UPDATE_FLASH_H
#define BOARD_LIMB_UPDATE_FLASH_H

// limb_update_flash_init — binds the hw hooks and calls
// limb_bus_update_receiver_init() with this board's APP slot size and the
// bench module-type placeholder.
void limb_update_flash_init(void);

// limb_update_flash_selftest — CLI word `limb-selftest`: ( -- ) stage a
// synthetic 8 KiB image through the receiver with no UART involved, verify
// the flash, print the measured erase/program/CRC times, and clear
// UPDATE_META again so the boot stub does not apply it.
void limb_update_flash_selftest(void);

#endif // BOARD_LIMB_UPDATE_FLASH_H
