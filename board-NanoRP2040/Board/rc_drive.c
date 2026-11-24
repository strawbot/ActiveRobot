// rc_drive.c — two-motor H-bridge + headlight GPIO driver for the RC-car
// retrofit.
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
// pins were — do that (continuity-check D2/D3/D4/D5/D6 against the Nano
// header silkscreen) before the first power-on with motors attached.
//
//   signal            Arduino pin   RP2040 GPIO
//   Motor A IN1       D2            GPIO25
//   Motor A IN2       D3            GPIO15
//   Motor B IN1       D4            GPIO16
//   Motor B IN2       D5            GPIO17
//   Headlight (FET)   D6            GPIO18
//
// None of these overlap the NINA-W102 module's own pins (GPIO2/3/8/9/10/11/14
// — see nina_spi.c), the onboard LED (GPIO6), or the exposed-header
// SPI0/I2C0 pins (GPIO4/6/7, GPIO12/13) — left free for other peripherals
// (e.g. an external IMU breakout on I2C0, or SPI0 for something else).
//
// ── Wiring this expects ──────────────────────────────────────────────────
//
// A dual H-bridge driver (TB6612FNG, DRV8833, or similar) with per-motor
// IN1/IN2 direction inputs and no separate PWM/enable input wired here —
// this first pass is digital direction only (full speed, no throttle), so
// the driver's STBY/enable pin should be wired directly to 3V3 (always
// enabled) rather than to a GPIO. Forward = IN1 high/IN2 low, reverse =
// IN1 low/IN2 high, stop = both low (coast, matches TB6612/DRV8833 "both
// inputs low" = coast; this is NOT a short-brake stop).
//
// The headlight line drives a logic-level N-FET gate (low-side switch for
// the existing LED string), not the LEDs directly — GPIO18 cannot source
// the current an LED string needs.
//
// ── Deliberately out of scope this pass ───────────────────────────────────
//
// No PWM speed control: RP2040's PWM peripheral isn't vendored under
// pico-sdk/ yet (only hardware_gpio/spi/timer/clocks/... are — see
// board-NanoRP2040/pico-sdk/rp2_common/). Digital-only direction control
// matches top-level CLAUDE.md's "Simplicity"/"Minimal" and is enough for
// first-pass forward/back/left-or-right control; PWM is a follow-up that
// needs vendoring hardware_pwm the same way nina_spi.c's SPI1 use needed
// hardware_spi.

#include "hardware/gpio.h"

#include "rc_drive.h"

#define MOTOR_A_IN1_PIN 25
#define MOTOR_A_IN2_PIN 15
#define MOTOR_B_IN1_PIN 16
#define MOTOR_B_IN2_PIN 17
#define HEADLIGHT_PIN   18

static bool rc_drive_initialized = false;

static void out_pin(uint pin, bool value) {
    gpio_init(pin);
    gpio_set_dir(pin, true);
    gpio_put(pin, value);
}

void rc_drive_init(void) {
    if (rc_drive_initialized) return;

    out_pin(MOTOR_A_IN1_PIN, 0);
    out_pin(MOTOR_A_IN2_PIN, 0);
    out_pin(MOTOR_B_IN1_PIN, 0);
    out_pin(MOTOR_B_IN2_PIN, 0);
    out_pin(HEADLIGHT_PIN, 0);

    rc_drive_initialized = true;
}

static void set_motor(uint in1_pin, uint in2_pin, bool in1, bool in2) {
    gpio_put(in1_pin, in1);
    gpio_put(in2_pin, in2);
}

void rc_motor_forward(rc_motor_t m) {
    if (m == RC_MOTOR_A) set_motor(MOTOR_A_IN1_PIN, MOTOR_A_IN2_PIN, 1, 0);
    else                 set_motor(MOTOR_B_IN1_PIN, MOTOR_B_IN2_PIN, 1, 0);
}

void rc_motor_reverse(rc_motor_t m) {
    if (m == RC_MOTOR_A) set_motor(MOTOR_A_IN1_PIN, MOTOR_A_IN2_PIN, 0, 1);
    else                 set_motor(MOTOR_B_IN1_PIN, MOTOR_B_IN2_PIN, 0, 1);
}

void rc_motor_stop(rc_motor_t m) {
    if (m == RC_MOTOR_A) set_motor(MOTOR_A_IN1_PIN, MOTOR_A_IN2_PIN, 0, 0);
    else                 set_motor(MOTOR_B_IN1_PIN, MOTOR_B_IN2_PIN, 0, 0);
}

void rc_headlight_on(void)  { gpio_put(HEADLIGHT_PIN, 1); }
void rc_headlight_off(void) { gpio_put(HEADLIGHT_PIN, 0); }
