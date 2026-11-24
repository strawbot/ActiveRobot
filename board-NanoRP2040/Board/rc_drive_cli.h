// rc_drive_cli.h — CLI words exercising rc_drive.c, for bench testing the
// motor/headlight wiring over USB before any wireless control exists.

#ifndef RC_DRIVE_CLI_H_
#define RC_DRIVE_CLI_H_

void motor_a_fwd_cli(void);
void motor_a_rev_cli(void);
void motor_a_stop_cli(void);
void motor_b_fwd_cli(void);
void motor_b_rev_cli(void);
void motor_b_stop_cli(void);
void rc_stop_cli(void);
void headlight_on_cli(void);
void headlight_off_cli(void);

#endif
