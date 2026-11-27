// dtmf_control.c — DTMF-driven robot control with a recordable sequence
// mode, on top of pdm_dtmf.c's digit/duration decoder and rc_drive.c's
// motor actions.
//
// Keypad mapping (standard "numpad as D-pad", chosen here -- not
// specified elsewhere, easy to change in dtmf_control_dispatch_action()
// if it doesn't match what's wanted):
//
//     1          2(fwd)      3
//     4(left)    5(stop)     6(right)
//     7          8(back)     9
//     *(play)    0(stop)     #(record)
//
// Two modes:
//
//   NORMAL (default) -- every confirmed digit dispatches its mapped
//   action immediately and plain-tap-vs-held makes no difference here
//   (an action either runs until a *different* action replaces it, like
//   "forward", or is momentary, like "stop" -- duration isn't part of
//   that). '*' in this mode plays back whatever sequence was last
//   recorded; '#' enters RECORDING.
//
//   RECORDING -- entered/left by '#' (which is never itself stored or
//   dispatched). Every other confirmed digit is appended to the
//   sequence buffer instead of acting live, clearing whatever was
//   recorded before. Digit and duration arrive as two separate events
//   from pdm_dtmf.c (the duration is only known once a press's run
//   actually ends -- see that file's header) so dtmf_control_poll()
//   appends a placeholder entry on the digit event and backfills its
//   duration on the matching duration event, found by taking the oldest
//   still-unfilled entry for that digit (correct as long as both queues
//   stay in arrival order per digit, which they do).
//
// Playback turns each recorded step's duration back into timing exactly
// the way it was described when this feature was proposed: a step held
// for less than DTMF_HOLD_THRESHOLD_MS was a quick tap -- "start this
// and keep going" -- so playback fires its action and advances to the
// next step on the next cooperative tick with no wait. A step held
// longer was a deliberate hold -- "do this for N seconds, then move on"
// -- so playback fires its action and waits exactly that long (after())
// before advancing. Reaching the end of the sequence always stops both
// motors, regardless of what the last step was, as a safety default.

#include <string.h>
#include <stdbool.h>
#include "dtmf_control.h"
#include "pdm_dtmf.h"
#include "rc_drive.h"
#include "tea.h"
#include "clocks.h"

// How often to drain pdm_dtmf.c's queues. Well under the ~80ms minimum
// hold the decoder can even register, so nothing is ever waiting long
// for this poll to notice it.
#define DTMF_CONTROL_POLL_MS 30

// A held step shorter than this plays back as "fire and move on
// immediately"; at or above it, playback actually waits this many ms
// before advancing. 300ms is comfortably above the ~80-120ms a quick,
// deliberate tap measured at in testing, and comfortably below a
// press someone's actually holding for a second or more.
#define DTMF_HOLD_THRESHOLD_MS 300

#define DTMF_CONTROL_SEQ_MAX 32

typedef enum { DTMF_CTRL_NORMAL, DTMF_CTRL_RECORDING, DTMF_CTRL_PLAYING } dtmf_control_mode_t;
static dtmf_control_mode_t dtmf_control_mode = DTMF_CTRL_NORMAL;

typedef struct { char digit; uint32_t duration_ms; } dtmf_control_step_t;
static dtmf_control_step_t dtmf_control_seq[DTMF_CONTROL_SEQ_MAX];
static uint32_t dtmf_control_seq_len = 0;

static uint32_t dtmf_control_playback_index = 0;

static void dtmf_control_dispatch_action(char digit) {
    switch (digit) {
        case '2': rc_motor_forward(RC_MOTOR_A); rc_motor_forward(RC_MOTOR_B); break;
        case '8': rc_motor_reverse(RC_MOTOR_A); rc_motor_reverse(RC_MOTOR_B); break;
        case '4': rc_motor_reverse(RC_MOTOR_A); rc_motor_forward(RC_MOTOR_B); break; // pivot left
        case '6': rc_motor_forward(RC_MOTOR_A); rc_motor_reverse(RC_MOTOR_B); break; // pivot right
        case '5': case '0': rc_motor_stop(RC_MOTOR_A); rc_motor_stop(RC_MOTOR_B); break;
        default: break; // '1','3','7','9','A'-'D': unmapped for now
    }
}

static void dtmf_control_playback_step(void) {
    if (dtmf_control_mode != DTMF_CTRL_PLAYING) return; // aborted (e.g. '#' pressed mid-playback)
    if (dtmf_control_playback_index >= dtmf_control_seq_len) {
        rc_motor_stop(RC_MOTOR_A);
        rc_motor_stop(RC_MOTOR_B);
        dtmf_control_mode = DTMF_CTRL_NORMAL;
        return;
    }
    dtmf_control_step_t step = dtmf_control_seq[dtmf_control_playback_index];
    dtmf_control_playback_index++;
    dtmf_control_dispatch_action(step.digit);
    if (step.duration_ms >= DTMF_HOLD_THRESHOLD_MS) {
        after(msec(step.duration_ms), dtmf_control_playback_step);
    } else {
        later(dtmf_control_playback_step);
    }
}

static void dtmf_control_start_playback(void) {
    if (dtmf_control_seq_len == 0) return; // nothing recorded -- '*' is a no-op
    dtmf_control_mode = DTMF_CTRL_PLAYING;
    dtmf_control_playback_index = 0;
    dtmf_control_playback_step();
}

static void dtmf_control_on_digit(char digit) {
    if (digit == '#') {
        if (dtmf_control_mode == DTMF_CTRL_PLAYING) {
            rc_motor_stop(RC_MOTOR_A); // '#' mid-playback aborts it -- safety first
            rc_motor_stop(RC_MOTOR_B);
        }
        if (dtmf_control_mode == DTMF_CTRL_RECORDING) {
            dtmf_control_mode = DTMF_CTRL_NORMAL; // stop recording, keep what's there
            // "back to heartbeat when done" -- drop the rapid blink
            // immediately rather than waiting out its own timeout, so
            // the end of recording is as visually crisp as the start.
            blink_dtmf_listening(0);
        } else {
            dtmf_control_mode = DTMF_CTRL_RECORDING; // (re)start recording, clearing the old sequence
            dtmf_control_seq_len = 0;
        }
        return;
    }

    if (dtmf_control_mode == DTMF_CTRL_RECORDING) {
        if (dtmf_control_seq_len < DTMF_CONTROL_SEQ_MAX) {
            dtmf_control_seq[dtmf_control_seq_len].digit = digit;
            dtmf_control_seq[dtmf_control_seq_len].duration_ms = 0; // backfilled by dtmf_control_on_duration
            dtmf_control_seq_len++;
        }
        return;
    }

    if (digit == '*') {
        dtmf_control_start_playback();
        return;
    }

    if (dtmf_control_mode == DTMF_CTRL_NORMAL) {
        dtmf_control_dispatch_action(digit);
    }
    // DTMF_CTRL_PLAYING: live digits are ignored while a sequence runs,
    // except '#' above, which can still abort it.
}

static void dtmf_control_on_duration(char digit, uint32_t duration_ms) {
    // Oldest still-unfilled entry for this digit -- correct pairing as
    // long as a digit's duration event arrives in the same order its
    // digit-confirm event did, which pdm_dtmf.c's own per-press ordering
    // guarantees.
    for (uint32_t i = 0; i < dtmf_control_seq_len; i++) {
        if (dtmf_control_seq[i].digit == digit && dtmf_control_seq[i].duration_ms == 0) {
            dtmf_control_seq[i].duration_ms = duration_ms;
            break;
        }
    }
}

static void dtmf_control_poll(void) {
    char digits[DTMF_QUEUE_CAP];
    uint32_t count;
    pdm_dtmf_read(digits, DTMF_QUEUE_CAP, &count);
    for (uint32_t i = 0; i < count; i++) dtmf_control_on_digit(digits[i]);

    char dur_digits[DTMF_QUEUE_CAP];
    uint32_t dur_ms[DTMF_QUEUE_CAP];
    uint32_t dur_count;
    pdm_dtmf_read_durations(dur_digits, dur_ms, DTMF_QUEUE_CAP, &dur_count);
    for (uint32_t i = 0; i < dur_count; i++) dtmf_control_on_duration(dur_digits[i], dur_ms[i]);

    // Keep the rapid blink alive for the WHOLE recording window, not
    // just flickering once per digit -- re-arming it every poll tick
    // (well under its own 1s window) means it stays lit continuously for
    // as long as mode==RECORDING, giving a clear, sustained "yes, I'm
    // recording" signal rather than one that visibly gaps between
    // keypresses.
    if (dtmf_control_mode == DTMF_CTRL_RECORDING) {
        blink_dtmf_listening(1);
    }

    after(msec(DTMF_CONTROL_POLL_MS), dtmf_control_poll);
}

// Forces back to NORMAL mode and stops both motors, bypassing the
// toggle-by-'#' logic -- a bench utility for recovering from a stuck
// recording/playing state without needing a physical '#' press (or, for
// playback, waiting it out), and a sane thing to reach for if a test run
// is left in an unknown mode.
void dtmf_control_reset(void) {
    dtmf_control_mode = DTMF_CTRL_NORMAL;
    dtmf_control_seq_len = 0;
    rc_motor_stop(RC_MOTOR_A);
    rc_motor_stop(RC_MOTOR_B);
    blink_dtmf_listening(0);
}

static bool dtmf_control_started = false;

void dtmf_control_init(void) {
    if (dtmf_control_started) return;
    dtmf_control_started = true;
    rc_drive_init();
    later(dtmf_control_poll);
    namedAction(dtmf_control_poll);
    namedAction(dtmf_control_playback_step);
}

// For the status CLI word.
void dtmf_control_get_status(int *mode, uint32_t *seq_len, char *out_digits,
                              uint32_t *out_durations_ms, uint32_t max_entries) {
    *mode = (int)dtmf_control_mode;
    uint32_t n = dtmf_control_seq_len < max_entries ? dtmf_control_seq_len : max_entries;
    for (uint32_t i = 0; i < n; i++) {
        out_digits[i] = dtmf_control_seq[i].digit;
        out_durations_ms[i] = dtmf_control_seq[i].duration_ms;
    }
    *seq_len = n;
}
