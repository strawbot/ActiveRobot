// usb_descriptors.c — USB device/config/string descriptors for the Nano
// RP2040 Connect CLI-over-CDC transport.
//
// CDC only this pass (no DFU Runtime class — see Board/board_cli.c's
// `uf2`/`dfu` words; no NCM — see board CLAUDE.md), so this is a single
// function at the device level: no Interface Association Descriptor is
// needed (IAD groups *multiple* classes under one composite driver; with
// only CDC present, TUD_CDC_DESCRIPTOR's own interfaces are the whole
// device). Compare board-NanoR4/Board/usb_init.c, which does need IAD once
// DFU Runtime sits alongside CDC.

#include <string.h>
#include "tusb.h"
#include "board_id.h"

enum {
    STRID_LANGID = 0,
    STRID_MANUFACTURER,
    STRID_PRODUCT,
    STRID_SERIAL,
    STRID_CDC,
};

#define EP_CDC_NOTIF 0x81   // EP1 IN  — CDC line-state notifications
#define EP_CDC_OUT   0x02   // EP2 OUT — CDC bulk data
#define EP_CDC_IN    0x82   // EP2 IN  — CDC bulk data

// ── Device descriptor ────────────────────────────────────────────────────────

static const tusb_desc_device_t device_desc = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0200,

    .bDeviceClass       = TUSB_CLASS_CDC,
    .bDeviceSubClass    = 0,
    .bDeviceProtocol    = 0,

    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,

    .idVendor           = 0xCafe,
    .idProduct          = 0x4010,   // distinct PID: Nano RP2040 Connect CDC CLI
    .bcdDevice          = 0x0100,

    .iManufacturer      = STRID_MANUFACTURER,
    .iProduct           = STRID_PRODUCT,
    .iSerialNumber      = STRID_SERIAL,

    .bNumConfigurations = 0x01,
};

uint8_t const *tud_descriptor_device_cb(void) {
    return (uint8_t const *)&device_desc;
}

// ── Configuration descriptor ─────────────────────────────────────────────────
// 2 interfaces: CDC control (0) + CDC data (1), emitted together by
// TUD_CDC_DESCRIPTOR from a single itfnum.

#define NUM_INTERFACES   2
#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN)

static const uint8_t config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, NUM_INTERFACES, 0, CONFIG_TOTAL_LEN, 0x00, 100),
    TUD_CDC_DESCRIPTOR(0, STRID_CDC, EP_CDC_NOTIF, 8, EP_CDC_OUT, EP_CDC_IN, 64),
};

uint8_t const *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return config_desc;
}

// ── String descriptors ───────────────────────────────────────────────────────
//
// Serial is the board's name, see board_id.c: "ActiveRobot" + 3 hex digits
// hashed from the RP2040's attached flash's unique ID, same scheme as every
// other board's board_id.c. It used to be the fixed string
// "ActiveRobot-NanoRP2040", so two boards were identical to the host (same
// VID/PID/serial) and macOS showed only one of them.

static const char *const string_desc_arr[] = {
    (const char[]){ 0x09, 0x04 },   // 0: language — English (0x0409)
    "TimbreWorks",                   // 1: manufacturer
    "ActiveRobot",                   // 2: product
    "",                              // 3: serial — built from the chip's unique ID, see board_serial()
    "TimbreOS CDC",                  // 4: CDC interface
};

uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;

    static uint16_t desc_str[34];
    uint8_t chr_count;

    if (index == 0) {
        memcpy(&desc_str[1], string_desc_arr[0], 2);
        chr_count = 1;
    } else {
        if (index >= (uint8_t)(sizeof(string_desc_arr) / sizeof(string_desc_arr[0]))) {
            return NULL;
        }
        const char *str = (index == STRID_SERIAL) ? board_serial() : string_desc_arr[index];
        chr_count = (uint8_t)strlen(str);
        if (chr_count > 33) chr_count = 33;
        for (uint8_t i = 0; i < chr_count; i++) {
            desc_str[1 + i] = (uint16_t)str[i];
        }
    }

    desc_str[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2u * chr_count + 2u));
    return desc_str;
}
