// rc_drive.c — two-motor H-bridge driver + charge-safety interlock for the
// RC-car retrofit.
//
// ── Pin mapping ──────────────────────────────────────────────────────────
//
// Arduino pin -> RP2040 GPIO, from ArduinoCore-mbed's own
// variants/NANO_RP2040_CONNECT/variant.cpp (g_APinDescription[], "pN" names)
// and pins_arduino.h, fetched from upstream source for this pass (not
// guessed). The "pN == GPIOn" reading of that table is corroborated by two
// independent, already-hardware-verified facts recorded in this board's own
// nina_spi.c: it documents the exposed-header SPI0 as GPIO4/6/7 and I2C0 as
// GPIO12/13, and variant.cpp's D11/D12/D13/D18/D19 entries (p7/p4/p6/p12/p13)
// land on exactly those GPIOs — including D13 landing on GPIO6, which is
// this board's own already-in-use LED_PIN (project_defs.h). That agreement
// across two unrelated sources is why the mapping below is trusted, but it
// has NOT been confirmed with a meter on real hardware the way nina_spi.c's
// pins were — do that (continuity-check D2-D7 against the Nano header
// silkscreen) before the first power-on with motors attached.
//
// Which Arduino pin lands on which physical J2 header pad is fixed by the
// Nano's own standard 30-pin perimeter numbering (pad1=TX1, pad2=RX0,
// pad3=RESET, pad4=GND, pad5=D2, pad6=D3, ... pad17=3V3, pad19-26=A0-A7,
// pad29=GND, pad30=VIN) — corroborated by this board's own net names at
// every one of those positions (NANO_TX1/RX0/RST_SPARE, NANO_3V3,
// NANO_A0-A7_SPARE, the second PACK_GND/GND, SYS_5V/VIN). D2 (pad5) is
// CHG_STAT on this board, not a motor pin — the direction/sleep pins below
// start one Arduino-pin later than a first glance at "D2..D6" suggests.
//
//   signal            Arduino pin   RP2040 GPIO
//   CHG_STAT (input)  D2            GPIO25
//   Motor A IN1       D3            GPIO15
//   Motor A IN2       D4            GPIO16
//   Motor B IN1       D5            GPIO17
//   Motor B IN2       D6            GPIO18
//   HBRIDGE_SLEEP     D7            GPIO19
//
// None of these overlap the NINA-W102 module's own pins (GPIO2/3/8/9/10/11/14
// — see nina_spi.c), the onboard LED (GPIO6), or the exposed-header
// SPI0/I2C0 pins (GPIO4/6/7, GPIO12/13) — left free for other peripherals
// (e.g. an external IMU breakout on I2C0, or SPI0 for something else).
//
// ── Wiring this expects ──────────────────────────────────────────────────
//
// A dual H-bridge driver (DRV8833) with per-motor IN1/IN2 direction inputs
// and no separate PWM input wired here — this first pass is digital
// direction only (full speed, no throttle). nSLEEP (HBRIDGE_SLEEP) is
// pulled low by R5 (100k, "default-off") so the driver starts disabled on
// power-up and stays that way until GPIO19 is driven high — it is NOT
// hardwired to 3V3 as an earlier pass of this file assumed. Forward = IN1
// high/IN2 low, reverse = IN1 low/IN2 high, stop = both low (coast, matches
// DRV8833 "both inputs low" = coast; this is NOT a short-brake stop).
//
// CHG_STAT is the MCP73831 charger's open-drain STAT output (R2 pulls it
// up externally): low while actively charging, high otherwise. J1's DC
// jack has its own switch contact that used to carry the motor driver's
// ground return (MOTOR_GND_RET), opening it while a charge plug was
// inserted as a mechanical charge/drive interlock — that contact proved
// unreliable (it can stick open), so MOTOR_GND_RET and PACK_GND are now
// tied together directly on the PCB and this GPIO check is the interlock
// instead: rc_motor_forward()/rc_motor_reverse() refuse to drive while
// CHG_STAT reads active, falling back to rc_motor_stop()'s coast state.
//
// ── Deliberately out of scope this pass ───────────────────────────────────
//
// No PWM speed control: RP2040's PWM peripheral isn't vendored under
// pico-sdk/ yet (only hardware_gpio/spi/timer/clocks/... are — see
// board-NanoRP2040/pico-sdk/rp2_common/). Digital-only direction control
// matches top-level CLAUDE.md's "Simplicity"/"Minimal" and is enough for
// first-pass forward/back/left-or-right control; PWM is a follow-up that
// needs vendoring hardware_pwm the same way nina_spi.c's SPI1 use needed
// hardware_spi. LED1-6_DRV (J2 pads 11-16, Arduino D8-D13) are also out of
// scope here — this file only drives the two motors and the driver's own
// enable/status pins.

#include "hardware/gpio.h"

#include "rc_drive.h"

#define CHG_STAT_PIN     25
#define MOTOR_A_IN1_PIN  15
#define MOTOR_A_IN2_PIN  16
#define MOTOR_B_IN1_PIN  17
#define MOTOR_B_IN2_PIN  18
#define HBRIDGE_SLEEP_PIN 19

static bool rc_drive_initialized = false;

static void out_pin(uint pin, bool value) {
    gpio_init(pin);
    gpio_set_dir(pin, true);
    gpio_put(pin, value);
}

static void in_pin(uint pin) {
    gpio_init(pin);
    gpio_set_dir(pin, false);
}

void rc_drive_init(void) {
    if (rc_drive_initialized) return;

    in_pin(CHG_STAT_PIN);
    out_pin(MOTOR_A_IN1_PIN, 0);
    out_pin(MOTOR_A_IN2_PIN, 0);
    out_pin(MOTOR_B_IN1_PIN, 0);
    out_pin(MOTOR_B_IN2_PIN, 0);
    out_pin(HBRIDGE_SLEEP_PIN, 1);

    rc_drive_initialized = true;
}

// CHG_STAT is open-drain, pulled up by R2: low means the MCP73831 is
// actively charging the pack.
static bool rc_is_charging(void) {
    return !gpio_get(CHG_STAT_PIN);
}

static void set_motor(uint in1_pin, uint in2_pin, bool in1, bool in2) {
    gpio_put(in1_pin, in1);
    gpio_put(in2_pin, in2);
}

void rc_motor_forward(rc_motor_t m) {
    if (rc_is_charging()) { rc_motor_stop(m); return; }
    if (m == RC_MOTOR_A) set_motor(MOTOR_A_IN1_PIN, MOTOR_A_IN2_PIN, 1, 0);
    else                 set_motor(MOTOR_B_IN1_PIN, MOTOR_B_IN2_PIN, 1, 0);
}

void rc_motor_reverse(rc_motor_t m) {
    if (rc_is_charging()) { rc_motor_stop(m); return; }
    if (m == RC_MOTOR_A) set_motor(MOTOR_A_IN1_PIN, MOTOR_A_IN2_PIN, 0, 1);
    else                 set_motor(MOTOR_B_IN1_PIN, MOTOR_B_IN2_PIN, 0, 1);
}

void rc_motor_stop(rc_motor_t m) {
    if (m == RC_MOTOR_A) set_motor(MOTOR_A_IN1_PIN, MOTOR_A_IN2_PIN, 0, 0);
    else                 set_motor(MOTOR_B_IN1_PIN, MOTOR_B_IN2_PIN, 0, 0);
}
