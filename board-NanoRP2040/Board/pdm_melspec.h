// pdm_melspec.h -- continuous on-device mel-spectrogram feature extraction
// over the same 16kHz CIC-decimated PCM stream pdm_dtmf.c runs its Goertzel
// filters against. See pdm_melspec.c's file header for the per-frame
// pipeline (window -> 256-pt FFT -> mel filterbank -> VAD energy gate).
//
// This produces the feature vectors a keyword-spotting CNN would consume
// on Core1 -- the CNN itself (and its trained weights) is out of scope
// here; it needs real collected audio and an offline training pipeline
// this firmware session can't produce. This module stops at "here is the
// feature vector for the most recent frame judged to contain speech."

#ifndef PDM_MELSPEC_H_
#define PDM_MELSPEC_H_

#include <stdint.h>
#include <stdbool.h>
#include "melspec_tables.h" // MELSPEC_NUM_MEL

// Drains the most recent frame's mel-band energies into out_bands (length
// MELSPEC_NUM_MEL) if a new one has completed AND the VAD energy gate
// judged it active (see pdm_melspec_calibrate_start); returns false
// otherwise (nothing new, or the frame was judged silence) and leaves
// out_bands untouched. Single-slot, not a queue -- call often enough not
// to miss frames (one every 16ms), same as a CNN's input stage would.
bool pdm_melspec_read(uint32_t out_bands[MELSPEC_NUM_MEL]);

// Live snapshot of the VAD energy gate, updated every frame regardless of
// gate state -- for tuning against pdm_melspec_calibrate_start's baseline.
// out_energy_norm: 1000 means "exactly at the quiet-room baseline", same
// convention as pdm_dtmf_level's normalized magnitudes.
void pdm_melspec_level(uint32_t *out_energy_norm, bool *out_active);

// Measures the quiet-room baseline frame energy, averaged over `seconds`,
// as the VAD gate's noise floor. Run in a quiet room before relying on
// pdm_melspec_read. Non-blocking: starts and returns immediately.
void pdm_melspec_calibrate_start(uint32_t seconds);

// True while still calibrating (*elapsed_ms/*total_ms show progress);
// false once done.
bool pdm_melspec_calibrating(uint32_t *elapsed_ms, uint32_t *total_ms);

// Called by pdm_mic.c's pdm_process_buffer() with each freshly captured
// raw byte buffer, alongside pdm_dtmf_feed's identical sibling hook.
// Always active once pdm_mic_init() has run.
void pdm_melspec_feed(const uint8_t *buf, int n_bytes);

#endif
