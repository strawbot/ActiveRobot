#ifndef TUSB_CONFIG_H
#define TUSB_CONFIG_H

// ── Board / controller ────────────────────────────────────────────────────────
//
// RP2040's own USB device peripheral, via this repo's vendored tinyusb/ and
// its portable/raspberrypi/rp2040 driver. No DFU Runtime class here (see
// Board/board_cli.c's `update` word) — RP2040's own ROM bootloader is
// entered directly via reset_usb_boot(), not negotiated over a USB class.

#define CFG_TUSB_MCU                OPT_MCU_RP2040
#define CFG_TUSB_OS                 OPT_OS_NONE          // no RTOS — tea.c handles scheduling
#define CFG_TUSB_DEBUG              0

#define CFG_TUSB_RHPORT0_MODE       (OPT_MODE_DEVICE | OPT_MODE_FULL_SPEED)

// ── Memory ────────────────────────────────────────────────────────────────────

#define CFG_TUSB_MEM_SECTION
#define CFG_TUSB_MEM_ALIGN          __attribute__((aligned(4)))

// ── Device stack ──────────────────────────────────────────────────────────────

#define CFG_TUD_ENDPOINT0_SIZE      64

// ── Class drivers ─────────────────────────────────────────────────────────────
//
// CDC ACM only this pass, for the CLI — mirrors the USART transport pattern
// used by boards that have a physical UART. muscle_sr/limb_uart/USB-NCM-web
// are explicitly out of scope (see board CLAUDE.md).

#define CFG_TUD_CDC                 1
#define CFG_TUD_CDC_RX_BUFSIZE      256
#define CFG_TUD_CDC_TX_BUFSIZE      1024 // a mic-stream frame is 262 bytes; room for several
#define CFG_TUD_CDC_EP_BUFSIZE      64

#define CFG_TUD_DFU_RUNTIME         0
#define CFG_TUD_DFU                 0
#define CFG_TUD_MSC                 0
#define CFG_TUD_HID                 0
#define CFG_TUD_MIDI                0
#define CFG_TUD_VENDOR              0
#define CFG_TUD_AUDIO               0
#define CFG_TUD_VIDEO               0
#define CFG_TUD_USBTMC              0
#define CFG_TUD_BTH                 0
#define CFG_TUD_ECM_RNDIS           0
#define CFG_TUD_NCM                 0

#endif // TUSB_CONFIG_H
