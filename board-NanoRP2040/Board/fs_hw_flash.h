// Board/fs_hw_flash.h — this board's hardware bind for Robot/storage/fs.
// Same role as board-NanoR4/Board/fs_hw_flash.h, different chip.

#ifndef BOARD_FS_HW_FLASH_H
#define BOARD_FS_HW_FLASH_H

// Binds Robot/storage/fs to the upper 15M of this chip's 16M QSPI flash
// (the lower 1M is firmware -- see memmap_activerobot.ld's ASSERT),
// mounting it (formatting once if blank or unreadable). Call once, after
// multicore_launch_core1() and flash_lockout_victim_init(): every actual
// erase/program this binds dispatches to Core1 and parks Core0 via
// flash_lockout for the duration (see fs_hw_flash.c), so both need to
// exist first.
void fs_hw_flash_init(void);

#endif // BOARD_FS_HW_FLASH_H
