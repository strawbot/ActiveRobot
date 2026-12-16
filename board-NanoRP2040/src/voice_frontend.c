#define ONSET_ENERGY 600000u
#define ONSET_FRAMES 3
#define ONSET_PREROLL 6   /* keep equal to ONSET_PREROLL in Scripts/train_and_export_voice.py */
#include "voice_frontend.h"
#include <string.h>

/* Precomputed Q15 twiddle table (cos/sin) for 256-pt radix-2 FFT */
static int16_t fft_cos_q15[VOICE_FFT_SIZE / 2];
static int16_t fft_sin_q15[VOICE_FFT_SIZE / 2];
static bool tables_initialized = false;

/* Fast integer natural log approximation for Q15 energy -> log-Mel */
static int32_t fast_log_q16(uint32_t x) {
    if (x == 0) return -589824; /* ~ -9.0 in Q16 */
    int32_t lz = __builtin_clz(x);
    int32_t exp = 31 - lz;
    /* Normalize mantissa to [1.0, 2.0) in Q15 */
    uint32_t mant = (exp >= 15) ? (x >> (exp - 15)) : (x << (15 - exp));
    /* Linear + quadratic fit for ln(1 + f) where f = (mant - 32768)/32768 */
    int32_t f = (int32_t)mant - 32768;
    int32_t ln_mant = f - ((f * f) >> 16);
    /* ln(2) in Q16 = 45426 */
    return (exp - 15) * 45426 + (ln_mant << 1);
}

static void init_fft_tables(void) {
    if (tables_initialized) return;
    /* Taylor / CORDIC-free integer sin/cos generation at boot */
    for (int i = 0; i < VOICE_FFT_SIZE / 2; i++) {
        /* Angle = 2 * pi * i / 256; compute via double at init only */
        double angle = 6.283185307179586 * (double)i / (double)VOICE_FFT_SIZE;
        /* Avoid math.h dependency by polynomial approximation */
        double x = angle;
        if (x > 3.141592653589793) x -= 6.283185307179586;
        double x2 = x * x;
        double c = 1.0 - x2 * (0.5 - x2 * (0.0416666667 - x2 * 0.0013888889));
        double s = x * (1.0 - x2 * (0.1666666667 - x2 * (0.0083333333 - x2 * 0.0001984127)));
        if (c > 1.0) c = 1.0;
        if (c < -1.0) c = -1.0;
        if (s > 1.0) s = 1.0;
        if (s < -1.0) s = -1.0;
        fft_cos_q15[i] = (int16_t)(c * 32767.0);
        fft_sin_q15[i] = (int16_t)(s * 32767.0);
    }
    tables_initialized = true;
}

static void fft256_q15(int16_t *real, int16_t *imag) {
    /* Bit-reversal permutation */
    uint8_t j = 0;
    for (uint16_t i = 0; i < VOICE_FFT_SIZE; i++) {
        if (i < j) {
            int16_t tr = real[i]; real[i] = real[j]; real[j] = tr;
            int16_t ti = imag[i]; imag[i] = imag[j]; imag[j] = ti;
        }
        uint8_t bit = VOICE_FFT_SIZE >> 1;
        while (j & bit) {
            j ^= bit;
            bit >>= 1;
        }
        j |= bit;
    }

    /* Cooley-Tukey radix-2 decimation-in-time with 1/2 scaling per stage to prevent overflow */
    for (uint16_t len = 2; len <= VOICE_FFT_SIZE; len <<= 1) {
        uint16_t half = len >> 1;
        uint16_t step = VOICE_FFT_SIZE / len;
        for (uint16_t i = 0; i < VOICE_FFT_SIZE; i += len) {
            uint16_t tw_idx = 0;
            for (uint16_t k = 0; k < half; k++) {
                int32_t wr = fft_cos_q15[tw_idx];
                int32_t wi = -fft_sin_q15[tw_idx];
                tw_idx += step;

                uint16_t idx1 = i + k;
                uint16_t idx2 = idx1 + half;

                int32_t xr = real[idx2];
                int32_t xi = imag[idx2];

                int32_t tr = (wr * xr - wi * xi) >> 15;
                int32_t ti = (wr * xi + wi * xr) >> 15;

                int32_t ur = real[idx1];
                int32_t ui = imag[idx1];

                real[idx1] = (int16_t)((ur + tr) >> 1);
                imag[idx1] = (int16_t)((ui + ti) >> 1);
                real[idx2] = (int16_t)((ur - tr) >> 1);
                imag[idx2] = (int16_t)((ui - ti) >> 1);
            }
        }
    }
}

/* Does the 60-hop window now in the ring look like a spoken word? See GATE_* in voice_frontend.h. */
static bool window_gate_ok(const voice_frontend_t *fe) {
    uint8_t z[VOICE_NUM_FRAMES];
    int nl = 0, run = 0, longest = 0, first = -1, last = -1;
    uint8_t r = fe->frame_write_idx;                 /* oldest hop */
    for (int t = 0; t < VOICE_NUM_FRAMES; t++) {
        if (fe->hop_loud[r]) {
            z[nl++] = fe->hop_zcr[r];
            if (++run > longest) longest = run;
            if (first < 0) first = t;
            last = t;
        } else {
            run = 0;
        }
        r = (r + 1) % VOICE_NUM_FRAMES;
    }
    if (nl == 0 || longest < GATE_RUN_MIN || longest > GATE_RUN_MAX || last - first + 1 < GATE_SPAN_MIN) return false;
    for (int i = 1; i < nl; i++) {                   /* insertion sort: nl <= 60 */
        uint8_t v = z[i]; int j = i - 1;
        while (j >= 0 && z[j] > v) { z[j + 1] = z[j]; j--; }
        z[j + 1] = v;
    }
    return z[nl / 2] >= GATE_ZCR_MIN;
}

void voice_frontend_init(voice_frontend_t *fe) {
    init_fft_tables();
    memset(fe, 0, sizeof(voice_frontend_t));
}

bool voice_frontend_push_samples(voice_frontend_t *fe, const int16_t *pcm_128, int8_t out_spec[VOICE_NUM_FRAMES][VOICE_NUM_MELS]) {
    int16_t real[VOICE_FFT_SIZE];
    int16_t imag[VOICE_FFT_SIZE];
    uint32_t frame_energy = 0;
    uint16_t zcr = 0;

    /* Sign changes across the 256-sample frame (previous hop, then this one): the gate's zero-crossing count. */
    bool neg = fe->prev_half[0] < 0;
    for (int i = 1; i < VOICE_HOP_SIZE; i++) { bool n = fe->prev_half[i] < 0; zcr += n != neg; neg = n; }
    for (int i = 0; i < VOICE_HOP_SIZE; i++) { bool n = pcm_128[i] < 0; zcr += n != neg; neg = n; }

    /* Assemble 256-sample overlapped frame and apply Q15 Hann window */
    for (int i = 0; i < VOICE_HOP_SIZE; i++) {
        int32_t s0 = fe->prev_half[i];
        int32_t s1 = pcm_128[i];
        frame_energy += (uint32_t)(s1 * s1) >> 8;
        real[i] = (int16_t)((s0 * HANN_WINDOW_Q15[i]) >> 15);
        real[i + VOICE_HOP_SIZE] = (int16_t)((s1 * HANN_WINDOW_Q15[i + VOICE_HOP_SIZE]) >> 15);
        imag[i] = 0;
        imag[i + VOICE_HOP_SIZE] = 0;
        fe->prev_half[i] = (int16_t)s1;
    }

    fft256_q15(real, imag);

    /* Compute magnitude approximation |R| + |I| for bins 0..128 */
    uint16_t mag[VOICE_FFT_SIZE / 2 + 1];
    for (int k = 0; k <= VOICE_FFT_SIZE / 2; k++) {
        int32_t ar = real[k] < 0 ? -real[k] : real[k];
        int32_t ai = imag[k] < 0 ? -imag[k] : imag[k];
        mag[k] = (uint16_t)(ar + ai);
    }

    /* Apply 20-bin Q15 Mel filterbank and log compression */
    int32_t log_mels[VOICE_NUM_MELS];
    int32_t mean = 0;
    for (int m = 0; m < VOICE_NUM_MELS; m++) {
        uint32_t acc = 0;
        for (int k = 0; k <= VOICE_FFT_SIZE / 2; k++) {
            uint16_t w = MEL_FBANK_Q15[m][k];
            if (w) acc += (uint32_t)mag[k] * (uint32_t)w;
        }
        log_mels[m] = fast_log_q16((acc >> 10) + 1);
        mean += log_mels[m];
    }
    mean /= VOICE_NUM_MELS;

    /* Quantize frame column into circular buffer [-128, 127] */
    uint8_t col = fe->frame_write_idx;
    for (int m = 0; m < VOICE_NUM_MELS; m++) {
        int32_t val = (log_mels[m] - mean) >> 10;
        if (val > 127) val = 127;
        if (val < -128) val = -128;
        fe->spectrogram[col][m] = (int8_t)val;
    }
    fe->hop_loud[col] = frame_energy > ONSET_ENERGY;
    fe->hop_zcr[col] = (uint8_t)zcr;
    fe->frame_write_idx = (col + 1) % VOICE_NUM_FRAMES;

    if (fe->cooldown_frames > 0) {
        fe->cooldown_frames--;
        return false;
    }

    /* Onset-armed window. The model was trained on clips whose word starts
     * near frame 0, so the window must start just before the word. The old
     * gate (45 loud frames, net of quiet ones, ~720 ms) never fired on an
     * isolated word, whose loud part is only ~250 ms: it needed continuous
     * speech. Instead: ONSET_FRAMES consecutive loud frames mark the word
     * start; the window then runs until it holds VOICE_NUM_FRAMES frames,
     * beginning ONSET_PREROLL frames before the first loud one.
     * frame_energy is mean-square/2 (see above): 600000 is rms ~1100, above
     * room noise (rms 30-1000) and well below speech (rms 4000-10000). */
    if (fe->active_frames == 0) {            /* idle: look for an onset */
        if (frame_energy > ONSET_ENERGY) {
            if (++fe->onset_run >= ONSET_FRAMES) {
                fe->active_frames = ONSET_FRAMES + ONSET_PREROLL;  /* frames in the window so far */
                fe->onset_run = 0;
            }
        } else {
            fe->onset_run = 0;
        }
        return false;
    }
    if (++fe->active_frames >= VOICE_NUM_FRAMES) {
        fe->active_frames = 0;
        fe->cooldown_frames = 20; /* ~320 ms: let the word's tail die before listening for the next onset */
        if (!fe->gate_off && !window_gate_ok(fe)) { fe->windows_gated++; return false; }
        fe->windows_passed++;
        /* Unroll circular spectrogram into chronological order for Core 1 */
        uint8_t r = fe->frame_write_idx;
        for (int t = 0; t < VOICE_NUM_FRAMES; t++) {
            memcpy(out_spec[t], fe->spectrogram[r], VOICE_NUM_MELS);
            r = (r + 1) % VOICE_NUM_FRAMES;
        }
        return true;
    }
    return false;
}
