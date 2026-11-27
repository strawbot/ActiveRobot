// pdm_dtmf.h — continuous on-device DTMF (touchtone) decoder over the raw
// PDM bitstream pdm_mic.c captures. See pdm_dtmf.c's file header for how
// the fixed-point Goertzel detector works and why it's tuned the way it
// is. Standard keypad layout:
//
//           1209Hz  1336Hz  1477Hz  1633Hz
//    697Hz    1       2       3       A
//    770Hz    4       5       6       B
//    852Hz    7       8       9       C
//    941Hz    *       0       #       D
//
// A/B/C/D need a 4-column DTMF generator (most phones only send 0-9/*/#);
// still decoded the same way if present.

#ifndef PDM_DTMF_H_
#define PDM_DTMF_H_

#include <stdint.h>
#include <stdbool.h>

#define DTMF_QUEUE_CAP 16

// Drains up to `max` confirmed digit presses queued since the last call
// (oldest first) into `out_digits`; *out_count says how many. A no-op,
// harmless to call repeatedly, when nothing new has been pressed.
void pdm_dtmf_read(char *out_digits, uint32_t max, uint32_t *out_count);

// Drains up to `max` (digit, duration_ms) pairs for presses whose run
// has fully ended since the last call -- duration_ms is how long that
// digit was actually held (not just how long it took to confirm). A
// digit still being held when this is called won't appear until its
// run ends on some later call. Separate from pdm_dtmf_read's queue, so
// reading one doesn't disturb the other.
void pdm_dtmf_read_durations(char *out_digits, uint32_t *out_durations_ms, uint32_t max, uint32_t *out_count);

// Reports the 8 Goertzel magnitudes from the most recently completed
// ~40ms block, normalized against each filter's own calibrated baseline
// (see pdm_dtmf_calibrate_start) -- 1000 means "exactly at baseline",
// 3000 means "3x baseline". Order: row 697/770/852/941Hz then column
// 1209/1336/1477/1633Hz. Also reports whatever digit that block's
// numbers alone decode to (0 if none) -- not debounced/confirmed the way
// pdm_dtmf_read's queue is, just a live snapshot for calibrating
// thresholds against. Meaningless before the first calibration (every
// filter defaults to baseline=1, so readings look enormous).
void pdm_dtmf_level(uint32_t out_norm[8], char *out_candidate);

// Measures each of the 8 filters' own quiet-room baseline magnitude,
// averaged over `seconds`, and uses that as their individual noise floor
// for all future normalized comparisons (see this file's header for why
// that's necessary -- sigma-delta noise shaping gives each frequency a
// different baseline). Run this in a quiet room before relying on
// pdm_dtmf_read. Non-blocking: starts and returns immediately.
void pdm_dtmf_calibrate_start(uint32_t seconds);

// True while still calibrating (*elapsed_ms/*total_ms show progress);
// false once done (*elapsed_ms == *total_ms).
bool pdm_dtmf_calibrating(uint32_t *elapsed_ms, uint32_t *total_ms);

// Called by pdm_mic.c's pdm_process_buffer() with each freshly captured
// raw byte buffer. Always active once pdm_mic_init() has run -- this is a
// continuous background decoder, not a timed start/stop scan.
void pdm_dtmf_feed(const uint8_t *buf, int n_bytes);

#endif
