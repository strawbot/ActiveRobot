// rc_drive.h — board-local driver for two DC motors (H-bridge, digital
// direction only, no PWM speed control yet), with a charge-safety
// interlock on CHG_STAT. See rc_drive.c's file header for pin assignments,
// the wiring this expects, and what is deliberately out of scope this pass.

#ifndef RC_DRIVE_H_
#define RC_DRIVE_H_

typedef enum {
    RC_MOTOR_A,
    RC_MOTOR_B,
} rc_motor_t;

// Sets up the motor-driver GPIOs (direction pins, nSLEEP) and the CHG_STAT
// input. Idempotent. Leaves both motors stopped and the driver asleep
// until a forward/reverse call wakes it.
void rc_drive_init(void);

// Drives one motor forward, in reverse, or lets it coast (both H-bridge
// inputs low). forward()/reverse() silently fall back to stop() while
// CHG_STAT reports the pack is charging. Calling this before
// rc_drive_init() is undefined — callers go through the CLI words in
// rc_drive_cli.c, which call rc_drive_init() first.
void rc_motor_forward(rc_motor_t m);
void rc_motor_reverse(rc_motor_t m);
void rc_motor_stop(rc_motor_t m);

#endif
