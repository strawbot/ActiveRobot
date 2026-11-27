// pdm_melspec.c -- continuous on-device mel-spectrogram feature extraction.
// See pdm_melspec.h for the public API and why the CNN itself is out of
// scope here.
//
// Pipeline, once per 256-sample (16ms) frame of 16kHz PCM:
//   1. CIC3 decimate + DC-block the raw 1.28MHz PDM bits down to 16kHz --
//      the exact same math as pdm_dtmf.c's decimator (see that file's
//      header for why: 3rd-order CIC == a sinc^3 FIR, done cheaply via
//      integrator/comb stages). Deliberately a SEPARATE instance of that
//      decimator rather than sharing pdm_dtmf.c's, so this module can be
//      added, tuned, or ripped out without touching the already-verified
//      DTMF decoder -- the duplication is ~15 lines of stable, well-
//      understood math, not a growing abstraction.
//   2. VAD energy gate: compare this frame's raw energy (sum of squared
//      PCM samples, before windowing) against a calibrated quiet-room
//      baseline (same calibrate/level UX pattern as pdm_dtmf.c's). Below
//      threshold -> skip the FFT/mel work entirely for this frame; it's
//      silence, and there's no point spending Core0 cycles on it.
//   3. Hann-window the frame, run a 256-pt fixed-point radix-2 FFT (same
//      structure as pdm_fft_scan.c's, just N=256 and fed from decimated
//      PCM instead of raw bits), take the magnitude of bins 0..128
//      (DC..8kHz, the Nyquist of this 16kHz stream).
//   4. Apply the MELSPEC_NUM_MEL-band triangular mel filterbank (dense
//      Q15 weight matrix, melspec_tables.h) to collapse those 129 linear
//      bins into MELSPEC_NUM_MEL mel-band energies -- the feature vector
//      a keyword-spotting CNN would consume. Left as *linear* energy, not
//      log-compressed: whatever log/normalization scheme a future
//      training pipeline uses has to be matched here exactly, so that
//      choice is deferred until that pipeline exists rather than guessed
//      at now.
//
// melspec_tables.h (Hann window, FFT twiddles, mel filterbank) was
// generated offline with the python snippet this file's commit message
// records; regenerate it the same way if MELSPEC_N, MELSPEC_NUM_MEL, or
// the 16kHz PCM rate ever change.

#include <string.h>
#include "pdm_melspec.h"
#include "melspec_tables.h"
#include "tea.h" // to_msec
#include "clocks.h" // get_ticks

#define MELSPEC_HALF (MELSPEC_N / 2) // 128
#define MELSPEC_NBINS (MELSPEC_HALF + 1) // 129, bins 0..Nyquist

// Same CIC3 decimation ratio/rate as pdm_dtmf.c -- see that file's header
// for the derivation (1.28MHz / 80 = 16000Hz).
#define MELSPEC_CIC_DECIM 80

static uint32_t cic_i1 = 0, cic_i2 = 0, cic_i3 = 0;
static uint32_t cic_raw_count = 0;
static uint32_t cic_i3_prev1 = 0;
static int32_t cic_c1_prev = 0, cic_c2_prev = 0;
static int32_t dc_prev_in = 0, dc_prev_out = 0;

static int32_t melspec_frame_buf[MELSPEC_N];
static uint32_t melspec_frame_fill = 0;

static int32_t melspec_real[MELSPEC_N];
static int32_t melspec_imag[MELSPEC_N];

// Latest completed frame's mel-band energies, and whether pdm_melspec_read
// has already drained it -- a single slot, not a queue (see pdm_melspec.h).
static uint32_t melspec_last_bands[MELSPEC_NUM_MEL];
static bool melspec_last_ready = false;

// VAD energy gate state -- mirrors pdm_dtmf.c's baseline/calibrate pattern.
#define MELSPEC_NORM_SCALE 1000
#define MELSPEC_ACTIVE_RATIO 3 // frame judged "speech" above 3x quiet baseline
static uint64_t melspec_baseline = 1;
static uint32_t melspec_last_energy_norm = 0;
static bool melspec_last_active = false;

static volatile bool melspec_calibrating = false;
static uint64_t melspec_calib_sum = 0;
static uint32_t melspec_calib_frames = 0;
static uint32_t melspec_calib_start_ms = 0;
static uint32_t melspec_calib_total_ms = 0;

static uint32_t isqrt_u64(uint64_t v) {
    if (v == 0) return 0;
    uint64_t r = 1;
    while ((r * r) <= v) r <<= 1;
    uint64_t lo = 0, hi = r;
    while (lo < hi) {
        uint64_t mid = (lo + hi + 1) / 2;
        if (mid <= v / mid) lo = mid; else hi = mid - 1;
    }
    return (uint32_t)lo;
}

// Radix-2 DIT FFT in place over melspec_real/imag -- identical structure to
// pdm_fft_scan.c's fftscan_fft(), just sized for MELSPEC_N.
static void melspec_fft(void) {
    for (int i = 1, j = 0; i < MELSPEC_N; i++) {
        int bit = MELSPEC_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            int32_t tr = melspec_real[i]; melspec_real[i] = melspec_real[j]; melspec_real[j] = tr;
            int32_t ti = melspec_imag[i]; melspec_imag[i] = melspec_imag[j]; melspec_imag[j] = ti;
        }
    }
    for (int len = 2; len <= MELSPEC_N; len <<= 1) {
        int half = len >> 1;
        int step = MELSPEC_N / len;
        for (int i = 0; i < MELSPEC_N; i += len) {
            for (int k = 0; k < half; k++) {
                int tw_idx = k * step;
                int32_t wc = melspec_twiddle_cos[tw_idx];
                int32_t ws = melspec_twiddle_sin[tw_idx];
                int idx_e = i + k;
                int idx_o = i + k + half;
                int32_t or_ = melspec_real[idx_o], oi = melspec_imag[idx_o];
                int32_t tre = (int32_t)(((int64_t)wc * or_ - (int64_t)ws * oi) >> 15);
                int32_t tim = (int32_t)(((int64_t)wc * oi + (int64_t)ws * or_) >> 15);
                int32_t er = melspec_real[idx_e], ei = melspec_imag[idx_e];
                melspec_real[idx_e] = er + tre;
                melspec_imag[idx_e] = ei + tim;
                melspec_real[idx_o] = er - tre;
                melspec_imag[idx_o] = ei - tim;
            }
        }
    }
}

static void melspec_finish_frame(void) {
    // VAD energy gate first, on the raw (unwindowed) frame -- cheap
    // compared to the FFT, so always computed even when calibrating.
    uint64_t energy = 0;
    for (int i = 0; i < MELSPEC_N; i++) {
        int64_t s = melspec_frame_buf[i];
        energy += (uint64_t)(s * s);
    }

    if (melspec_calibrating) {
        melspec_calib_sum += energy;
        melspec_calib_frames++;
        uint32_t elapsed = to_msec(get_ticks()) - melspec_calib_start_ms;
        if (elapsed >= melspec_calib_total_ms) {
            melspec_calibrating = false;
            if (melspec_calib_frames > 0) {
                uint64_t avg = melspec_calib_sum / melspec_calib_frames;
                melspec_baseline = avg > 0 ? avg : 1;
            }
        }
    }

    uint32_t norm = (uint32_t)((energy * MELSPEC_NORM_SCALE) / melspec_baseline);
    melspec_last_energy_norm = norm;
    bool active = norm >= (MELSPEC_ACTIVE_RATIO * MELSPEC_NORM_SCALE);
    melspec_last_active = active;

    if (!active) return; // silence -- skip the FFT/mel work for this frame

    for (int i = 0; i < MELSPEC_N; i++) {
        int32_t windowed = (int32_t)(((int64_t)melspec_frame_buf[i] * melspec_hann[i]) >> 15);
        melspec_real[i] = windowed;
        melspec_imag[i] = 0;
    }
    melspec_fft();

    uint32_t mag[MELSPEC_NBINS];
    for (int k = 0; k < MELSPEC_NBINS; k++) {
        int64_t re = melspec_real[k], im = melspec_imag[k];
        mag[k] = isqrt_u64((uint64_t)(re * re + im * im));
    }

    for (int m = 0; m < MELSPEC_NUM_MEL; m++) {
        uint64_t acc = 0;
        for (int k = 0; k < MELSPEC_NBINS; k++) {
            int32_t w = melspec_mel_weights[m][k];
            if (w != 0) acc += (uint64_t)mag[k] * (uint32_t)w;
        }
        melspec_last_bands[m] = (uint32_t)(acc >> 15);
    }
    melspec_last_ready = true;
}

static void melspec_feed_pcm_sample(int32_t x) {
    melspec_frame_buf[melspec_frame_fill++] = x;
    if (melspec_frame_fill >= MELSPEC_N) {
        melspec_finish_frame();
        melspec_frame_fill = 0;
    }
}

bool pdm_melspec_read(uint32_t out_bands[MELSPEC_NUM_MEL]) {
    if (!melspec_last_ready) return false;
    memcpy(out_bands, melspec_last_bands, sizeof(melspec_last_bands));
    melspec_last_ready = false;
    return true;
}

void pdm_melspec_level(uint32_t *out_energy_norm, bool *out_active) {
    *out_energy_norm = melspec_last_energy_norm;
    *out_active = melspec_last_active;
}

void pdm_melspec_calibrate_start(uint32_t seconds) {
    if (seconds < 1) seconds = 1;
    melspec_calibrating = false;
    melspec_calib_sum = 0;
    melspec_calib_frames = 0;
    melspec_calib_total_ms = seconds * 1000u;
    melspec_calib_start_ms = to_msec(get_ticks());
    melspec_calibrating = true;
}

bool pdm_melspec_calibrating(uint32_t *elapsed_ms, uint32_t *total_ms) {
    *total_ms = melspec_calib_total_ms;
    *elapsed_ms = melspec_calibrating ? (to_msec(get_ticks()) - melspec_calib_start_ms) : melspec_calib_total_ms;
    return melspec_calibrating;
}

void pdm_melspec_feed(const uint8_t *buf, int n_bytes) {
    for (int i = 0; i < n_bytes; i++) {
        uint8_t byte = buf[i];
        for (int b = 7; b >= 0; b--) {
            int32_t x = ((byte >> b) & 1) ? 1 : -1;

            cic_i1 += (uint32_t)x;
            cic_i2 += cic_i1;
            cic_i3 += cic_i2;
            cic_raw_count++;
            if (cic_raw_count >= MELSPEC_CIC_DECIM) {
                cic_raw_count = 0;
                int32_t c1 = (int32_t)(cic_i3 - cic_i3_prev1);
                cic_i3_prev1 = cic_i3;
                int32_t c2 = c1 - cic_c1_prev;
                cic_c1_prev = c1;
                int32_t c3 = c2 - cic_c2_prev;
                cic_c2_prev = c2;

                int32_t dc_out = c3 - dc_prev_in + (995 * dc_prev_out) / 1000;
                dc_prev_in = c3;
                dc_prev_out = dc_out;

                melspec_feed_pcm_sample(dc_out);
            }
        }
    }
}
