// rc_drive_cli.c — CLI words exercising rc_drive.c (see rc_drive.c's file
// header for pin assignments and expected wiring).
//
// Each word calls rc_drive_init() first (idempotent, cheap — just a handful
// of gpio_init()/gpio_set_dir() calls, nothing like nina_init()'s blocking
// reset) so these work standalone from a cold boot with no separate init
// word required.

#include "printers.h"
#include "rc_drive.h"
#include "rc_drive_cli.h"

void motor_a_fwd_cli(void)  { rc_drive_init(); rc_motor_forward(RC_MOTOR_A); print("motor A: forward"); printCr(); }
void motor_a_rev_cli(void)  { rc_drive_init(); rc_motor_reverse(RC_MOTOR_A); print("motor A: reverse"); printCr(); }
void motor_a_stop_cli(void) { rc_drive_init(); rc_motor_stop(RC_MOTOR_A);    print("motor A: stop");    printCr(); }
void motor_b_fwd_cli(void)  { rc_drive_init(); rc_motor_forward(RC_MOTOR_B); print("motor B: forward"); printCr(); }
void motor_b_rev_cli(void)  { rc_drive_init(); rc_motor_reverse(RC_MOTOR_B); print("motor B: reverse"); printCr(); }
void motor_b_stop_cli(void) { rc_drive_init(); rc_motor_stop(RC_MOTOR_B);    print("motor B: stop");    printCr(); }

// One word that always stops both motors regardless of which is moving —
// the thing to reach for on the bench if a motor runs the wrong way.
void rc_stop_cli(void) {
    rc_drive_init();
    rc_motor_stop(RC_MOTOR_A);
    rc_motor_stop(RC_MOTOR_B);
    print("rc: both motors stopped"); printCr();
}

void headlight_on_cli(void)  { rc_drive_init(); rc_headlight_on();  print("headlight: on");  printCr(); }
void headlight_off_cli(void) { rc_drive_init(); rc_headlight_off(); print("headlight: off"); printCr(); }
