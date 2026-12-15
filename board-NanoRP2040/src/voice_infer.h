#ifndef VOICE_INFER_H
#define VOICE_INFER_H

#include <stdint.h>
#include "voice_model_weights.h"

/* Pure C99 INT8 DS-CNN inference runner intended for RP2040 Core 1.
 * Takes a chronological [60][20] INT8 spectrogram and returns the top class ID
 * along with its confidence margin via *out_score (top logit minus runner-up, INT8 output units).
 */
voice_cmd_t voice_infer_run(const int8_t spectrogram[VOICE_NUM_FRAMES][VOICE_NUM_MELS], int32_t *out_score);

#endif /* VOICE_INFER_H */
