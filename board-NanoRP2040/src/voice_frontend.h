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
} voice_frontend_t;

void voice_frontend_init(voice_frontend_t *fe);

/* Process one 128-sample (16 ms @ 8 kHz) PCM block on Core 0.
 * Runs in <0.6 ms using Q15 fixed-point FFT and MEL_FBANK_Q15.
 * Returns true when a 60-frame speech window is ready for Core 1 inference.
 */
bool voice_frontend_push_samples(voice_frontend_t *fe, const int16_t *pcm_128, int8_t out_spec[VOICE_NUM_FRAMES][VOICE_NUM_MELS]);

#endif /* VOICE_FRONTEND_H */
