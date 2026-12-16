#ifndef VOICE_FRONTEND_H
#define VOICE_FRONTEND_H

#include <stdint.h>
#include <stdbool.h>
#include "voice_model_weights.h"

#define VOICE_FFT_SIZE 256
#define VOICE_HOP_SIZE 128

typedef struct {
    int16_t prev_half[VOICE_HOP_SIZE];
    int8_t  spectrogram[VOICE_NUM_FRAMES][VOICE_NUM_MELS];
    uint8_t frame_write_idx;
    uint8_t active_frames;   /* 0 = idle; else frames in the current onset-armed window */
    uint8_t onset_run;       /* consecutive loud frames while idle */
    uint8_t cooldown_frames;
    /* Per-hop facts for the window gate, written in step with spectrogram[] (same circular index). */
    uint8_t hop_loud[VOICE_NUM_FRAMES];   /* 1 = frame energy above ONSET_ENERGY */
    uint8_t hop_zcr[VOICE_NUM_FRAMES];    /* sign changes in the 256-sample frame (0..255) */
    bool    gate_off;                     /* true = hand every window over, whatever it looks like */
    uint32_t windows_passed, windows_gated;
} voice_frontend_t;

void voice_frontend_init(voice_frontend_t *fe);

/* Process one 128-sample (16 ms @ 8 kHz) PCM block on Core 0.
 * Runs in <0.6 ms using Q15 fixed-point FFT and MEL_FBANK_Q15.
 * Returns true when a 60-frame speech window is ready for Core 1 inference.
 */
/* Window gate: cheap checks on the window's shape, so noise the CNN would still call a word never reaches it.
 * A window is dropped (push_samples returns false, windows_gated++) unless
 *   - its loud hops have a median zero-crossing count >= GATE_ZCR_MIN  (thumps, rumble and hum are low-frequency;
 *     speech has fricatives and formants: 0.02 vs 0.10 crossings per sample, measured),
 *   - its longest run of loud hops is GATE_RUN_MIN..GATE_RUN_MAX      (clicks are shorter; running speech is longer),
 *   - the first-to-last loud hop spans at least GATE_SPAN_MIN.
 * Thresholds measured on 495 word clips + 47 false-trigger windows (Scripts/gate_check.py): all words pass but
 * ~1%, ~77% of false triggers are dropped. */
#define GATE_ZCR_MIN 13      /* of 255 sign-change slots, ~0.05 */
#define GATE_RUN_MIN 6
#define GATE_RUN_MAX 30      /* 24 clipped two-syllable "marvin" (runs up to 25 hops); 30 costs no false-trigger rejection */
#define GATE_SPAN_MIN 6

bool voice_frontend_push_samples(voice_frontend_t *fe, const int16_t *pcm_128, int8_t out_spec[VOICE_NUM_FRAMES][VOICE_NUM_MELS]);

#endif /* VOICE_FRONTEND_H */
