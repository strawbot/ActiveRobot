// dtmf_control_cli.c — CLI words for dtmf_control.c (see its file header
// for the keypad mapping and mode behavior).

#include "printers.h"
#include "dtmf_control.h"
#include "dtmf_control_cli.h"

// Starts rc_drive + the DTMF->action control loop. Idempotent; call this
// once to turn the keypad "live" for driving the robot.
void dtmf_control_start_cli(void) {
    dtmf_control_init();
    print("dtmf-control: running -- 2/8=fwd/rev, 4/6=left/right, 5/0=stop, #=record, *=play");
    printCr();
}

// Bench recovery: force back to normal mode, clear any recorded
// sequence, and stop both motors, without needing a physical '#' press.
void dtmf_control_reset_cli(void) {
    dtmf_control_reset();
    print("dtmf-control: reset to normal mode, sequence cleared, motors stopped");
    printCr();
}

// Shows the current mode and, if anything's recorded, the sequence
// (digit=duration pairs; duration 0 means still mid-press/not yet known).
void dtmf_control_status_cli(void) {
    int mode;
    uint32_t seq_len;
    char digits[32];
    uint32_t durations[32];
    dtmf_control_get_status(&mode, &seq_len, digits, durations, 32);

    print("dtmf-control: mode=");
    switch (mode) {
        case 0: print("normal"); break;
        case 1: print("recording"); break;
        case 2: print("playing"); break;
        default: print("?"); break;
    }
    print(" seq=");
    if (seq_len == 0) {
        print("none");
    } else {
        for (uint32_t i = 0; i < seq_len; i++) {
            printChar((unsigned char)digits[i]);
            print("=");
            printDec(durations[i]);
            print("ms ");
        }
    }
    printCr();
}
