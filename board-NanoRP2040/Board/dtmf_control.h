// dtmf_control.h — DTMF-driven robot control with a recordable sequence
// mode, on top of pdm_dtmf.c's digit/duration decoder and rc_drive.c's
// motor actions. See dtmf_control.c's file header for the digit mapping,
// the mode state machine, and how recorded hold-durations translate into
// playback timing.

#ifndef DTMF_CONTROL_H_
#define DTMF_CONTROL_H_

#include <stdint.h>

// Starts rc_drive and the periodic poll of pdm_dtmf.c's digit/duration
// queues that drives everything else in this file. Idempotent; call it
// once (the CLI word does, so bench testing works standalone).
void dtmf_control_init(void);

// Forces back to NORMAL mode, clears any recorded sequence, and stops
// both motors -- a bench recovery utility, bypassing the normal '#'
// toggle. Safe to call any time after dtmf_control_init().
void dtmf_control_reset(void);

// For the status CLI word. *mode: 0=normal, 1=recording, 2=playing.
// Fills out_digits/out_durations_ms with up to max_entries steps of the
// currently recorded sequence (not the live queues -- see pdm_dtmf.h for
// those); *seq_len says how many were written.
void dtmf_control_get_status(int *mode, uint32_t *seq_len, char *out_digits,
                              uint32_t *out_durations_ms, uint32_t max_entries);

#endif
