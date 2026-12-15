#include "voice_infer.h"
#include <string.h>
#include <stdbool.h>

/* op0..op6 below assume TFLite's standard INT8 post-training quantization
 * folds each Conv2D/DepthwiseConv2D+BatchNorm+ReLU6 in
 * train_and_export_voice.py's build_dscnn() into one CONV_2D/
 * DEPTHWISE_CONV_2D op with a fused activation, GlobalAveragePooling2D
 * into one MEAN op, and Dense into one FULLY_CONNECTED op -- i.e. exactly
 * 7 weighted ops, in that order: conv, [dw, pw] x2, mean, fc. If
 * build_dscnn()'s layer sequence changes, re-check export_to_c_header()'s
 * op dump (the "op%d: %s" comments in the generated header) against the
 * calls below before trusting them.
 */

/* Static ping-pong activation buffers (~7.7 KB total, zero heap usage) */
static int8_t buf_a[30 * 10 * 16];
static int8_t buf_b[30 * 10 * 16];

/* The real INT8 TFLite requantization step: rescale an int32 accumulator
 * by this op's own (input_scale * weight_scale[channel] / output_scale),
 * round, add the output's zero point, and clamp to int8. apply_relu
 * floors the result at output_zp instead of -128, since a fused ReLU6's
 * "0" is whatever int8 code that op's own output quantization assigned
 * it -- not necessarily literal 0. See train_and_export_voice.py's
 * export_to_c_header() for where scale_ratio and the zero points come
 * from (opN_weight_scale, OPN_INPUT_SCALE/ZP, OPN_OUTPUT_SCALE/ZP).
 */
static inline int8_t requantize(int32_t acc, float scale_ratio, int32_t output_zp, bool apply_relu) {
    float scaled = (float)acc * scale_ratio;
    int32_t q = (int32_t)(scaled + (scaled >= 0.0f ? 0.5f : -0.5f)) + output_zp;
    int32_t lo = apply_relu ? output_zp : -128;
    if (q < lo) q = lo;
    if (q > 127) q = 127;
    return (int8_t)q;
}

/* 3x3 Conv2D with stride 2 (60x20x1 -> 30x10x16) */
static void conv2d_3x3_s2(
    const int8_t *in, int in_h, int in_w, int32_t in_zp,
    const int8_t *weights, const int32_t *bias, const float *weight_scale,
    float input_scale, float output_scale, int32_t output_zp,
    int8_t *out, int out_c
) {
    int out_h = in_h / 2;
    int out_w = in_w / 2;
    for (int y = 0; y < out_h; y++) {
        for (int x = 0; x < out_w; x++) {
            for (int c = 0; c < out_c; c++) {
                int32_t acc = bias[c];
                /* TF "SAME" padding with stride 2 on an even input pads 0 before and
                 * 1 after ((out-1)*2 + 3 - in = 1, split pad_total/2 before), so the
                 * window starts AT y*2, not y*2 - 1. The -1 version was shifted one
                 * pixel in time and frequency and agreed with TFLite on only 93 of
                 * 247 test windows; this matches all 247 (Scripts/check_board_infer.py). */
                for (int ky = 0; ky < 3; ky++) {
                    int iy = y * 2 + ky;
                    if (iy >= in_h) continue;
                    for (int kx = 0; kx < 3; kx++) {
                        int ix = x * 2 + kx;
                        if (ix >= in_w) continue;
                        int32_t pixel = (int32_t)in[iy * in_w + ix] - in_zp;
                        int8_t w = weights[((ky * 3 + kx) * out_c) + c];
                        acc += pixel * (int32_t)w;
                    }
                }
                float ratio = (input_scale * weight_scale[c]) / output_scale;
                out[(y * out_w + x) * out_c + c] = requantize(acc, ratio, output_zp, true);
            }
        }
    }
}

/* 3x3 Depthwise Conv2D stride 1 (30x10x16 -> 30x10x16) */
static void dw_conv2d_3x3_s1(
    const int8_t *in, int h, int w, int channels, int32_t in_zp,
    const int8_t *weights, const int32_t *bias, const float *weight_scale,
    float input_scale, float output_scale, int32_t output_zp,
    int8_t *out
) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            for (int c = 0; c < channels; c++) {
                int32_t acc = bias[c];
                for (int ky = 0; ky < 3; ky++) {
                    int iy = y + ky - 1;
                    if (iy < 0 || iy >= h) continue;
                    for (int kx = 0; kx < 3; kx++) {
                        int ix = x + kx - 1;
                        if (ix < 0 || ix >= w) continue;
                        int32_t val = (int32_t)in[(iy * w + ix) * channels + c] - in_zp;
                        int8_t wt  = weights[(ky * 3 + kx) * channels + c];
                        acc += val * (int32_t)wt;
                    }
                }
                float ratio = (input_scale * weight_scale[c]) / output_scale;
                out[(y * w + x) * channels + c] = requantize(acc, ratio, output_zp, true);
            }
        }
    }
}

/* 1x1 Pointwise Conv2D (30x10x16 -> 30x10x16) */
static void pw_conv2d_1x1(
    const int8_t *in, int spatial_len, int in_c, int32_t in_zp,
    const int8_t *weights, const int32_t *bias, const float *weight_scale,
    float input_scale, float output_scale, int32_t output_zp,
    int8_t *out, int out_c
) {
    for (int i = 0; i < spatial_len; i++) {
        const int8_t *in_px = &in[i * in_c];
        int8_t *out_px = &out[i * out_c];
        for (int oc = 0; oc < out_c; oc++) {
            int32_t acc = bias[oc];
            const int8_t *w_row = &weights[oc * in_c];
            for (int ic = 0; ic < in_c; ic++) {
                acc += ((int32_t)in_px[ic] - in_zp) * (int32_t)w_row[ic];
            }
            float ratio = (input_scale * weight_scale[oc]) / output_scale;
            out_px[oc] = requantize(acc, ratio, output_zp, true);
        }
    }
}

/* Global Average Pooling across `spatial_len` positions -- still an INT8
 * op with its own input/output quantization (TFLite requantizes a mean
 * the same as any other op), so it needs the same rescale, just without
 * per-channel weights and without a ReLU floor.
 */
static void global_avg_pool(
    const int8_t *in, int spatial_len, int channels, int32_t in_zp,
    float scale_ratio, int32_t output_zp, int8_t *out
) {
    for (int c = 0; c < channels; c++) {
        int32_t sum = 0;
        for (int i = 0; i < spatial_len; i++) sum += (int32_t)in[i * channels + c] - in_zp;
        float avg = (float)sum / (float)spatial_len;
        int32_t q = (int32_t)(avg * scale_ratio + (avg >= 0.0f ? 0.5f : -0.5f)) + output_zp;
        if (q < -128) q = -128;
        if (q > 127) q = 127;
        out[c] = (int8_t)q;
    }
}

voice_cmd_t voice_infer_run(const int8_t spectrogram[VOICE_NUM_FRAMES][VOICE_NUM_MELS], int32_t *out_score) {
    conv2d_3x3_s2(&spectrogram[0][0], VOICE_NUM_FRAMES, VOICE_NUM_MELS, OP0_INPUT_ZP,
                  op0_weight, op0_bias, op0_weight_scale,
                  OP0_INPUT_SCALE, OP0_OUTPUT_SCALE, OP0_OUTPUT_ZP, buf_a, 16);

    /* Block 1: Depthwise 3x3 -> buf_b, Pointwise 1x1 -> buf_a */
    dw_conv2d_3x3_s1(buf_a, 30, 10, 16, OP1_INPUT_ZP, op1_weight, op1_bias, op1_weight_scale,
                      OP1_INPUT_SCALE, OP1_OUTPUT_SCALE, OP1_OUTPUT_ZP, buf_b);
    pw_conv2d_1x1(buf_b, 300, 16, OP2_INPUT_ZP, op2_weight, op2_bias, op2_weight_scale,
                  OP2_INPUT_SCALE, OP2_OUTPUT_SCALE, OP2_OUTPUT_ZP, buf_a, 16);

    /* Block 2: Depthwise 3x3 -> buf_b, Pointwise 1x1 -> buf_a */
    dw_conv2d_3x3_s1(buf_a, 30, 10, 16, OP3_INPUT_ZP, op3_weight, op3_bias, op3_weight_scale,
                      OP3_INPUT_SCALE, OP3_OUTPUT_SCALE, OP3_OUTPUT_ZP, buf_b);
    pw_conv2d_1x1(buf_b, 300, 16, OP4_INPUT_ZP, op4_weight, op4_bias, op4_weight_scale,
                  OP4_INPUT_SCALE, OP4_OUTPUT_SCALE, OP4_OUTPUT_ZP, buf_a, 16);

    /* Global Average Pooling across 300 spatial positions (op5: MEAN) */
    int8_t pooled[16];
    global_avg_pool(buf_a, 300, 16, OP5_INPUT_ZP,
                     OP5_INPUT_SCALE / OP5_OUTPUT_SCALE, OP5_OUTPUT_ZP, pooled);

    /* Final Dense Layer (op6: FULLY_CONNECTED) -> argmax over VOICE_NUM_CLASSES.
     * op6_weight_scale is per output class (TFLite quantizes FULLY_CONNECTED
     * weights per output channel), so raw int32 accumulators are NOT on a
     * common scale across classes and can't be compared directly -- each
     * must be rescaled by its own class's weight_scale before comparing.
     * Logits are scaled into the model's own INT8 output units (what TFLite's
     * output tensor holds: acc * input_scale * weight_scale / output_scale; the
     * shared output zero point drops out of differences). *out_score is the
     * MARGIN: top logit minus runner-up, in those units. A real word wins by a
     * wide margin; the stray answers a noise burst or a word tail produce win
     * narrowly, so voice_cmd.c can reject low-margin windows.
     */
    float best = -3.0e38f, second = -3.0e38f;
    voice_cmd_t best_cmd = VOICE_CMD_SILENCE;
    const float to_q = OP6_INPUT_SCALE / OP6_OUTPUT_SCALE;

    for (int cls = 0; cls < VOICE_NUM_CLASSES; cls++) {
        int32_t acc = op6_bias[cls];
        for (int c = 0; c < 16; c++) {
            int32_t pixel = (int32_t)pooled[c] - OP6_INPUT_ZP;
            acc += pixel * (int32_t)op6_weight[cls * 16 + c];
        }
        float logit = (float)acc * op6_weight_scale[cls] * to_q;
        if (logit > best) {
            second = best;
            best = logit;
            best_cmd = (voice_cmd_t)cls;
        } else if (logit > second) {
            second = logit;
        }
    }

    if (out_score) *out_score = (int32_t)(best - second + 0.5f);
    return best_cmd;
}
