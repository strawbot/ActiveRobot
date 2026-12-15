// pdm_fft_scan.c — on-device frequency-peak scan over the raw PDM
// bitstream pdm_mic.c captures (mic-fft-scan/mic-fft-scan-dump).
//
// pdm_mic.c's mic-fft-start/dump captures a single ~51ms raw window and
// hands it to a host-side Python FFT -- that's how the mic's acoustic
// responsiveness was actually proven this session, but it needs a laptop.
// This module does the same kind of analysis standalone, on the RP2040
// itself, for however many seconds the user asks for.
//
// First version of this file pre-decimated the raw bits through a
// boxcar/CIC filter (80:1, landing on a 16kHz output rate) before the FFT,
// on the assumption that a time-domain low-pass+downsample is the normal
// way to get from a 1-bit PDM stream to something FFT-able. It didn't
// work: on real mic input the decimated samples came back clustered at 0,
// +-2 (a `mic-fft-debugblock` dump proved it directly) -- far below the
// ~9 stddev a boxcar sum of 80 genuinely random +-1 bits would produce.
// This matches something already established earlier this session (the
// per-32-bit-word popcount stddev measured ~0.576 against a theoretical
// random 2.83): this mic's raw bitstream has very low *local* variance --
// a short window's sum barely moves regardless of what's actually
// playing, the same "idle toggle" character that made every short-window
// level metric in pdm_mic.c itself (not just here) blind to sound. The
// FFT that actually proved this mic responds to sound (this file's own
// header, and pdm_mic.c's) never decimated first -- it ran a big FFT
// directly on the raw 1.28MHz bipolar bit sequence, where the sigma-delta
// modulator's own noise shaping keeps the *low* end (where real audio
// lives) relatively clean on its own, with no pre-filtering needed.
//
// So this version does the same thing, just smaller than the host-side
// script's 65536-bit window (which needs a numpy FFT; here it's Q15
// fixed-point by hand on a Cortex-M0+ with no FPU):
//
//   1. Window + FFT: every FFTSCAN_N (4096) raw sampled bits (3.2ms at
//      1.28MHz, no decimation) is Hann-windowed and run through a
//      fixed-point radix-2 FFT against a precomputed twiddle/window table
//      (generated once, offline, into fftscan_tables.h) -- no runtime
//      trig, no soft-float.
//   2. Average: each block's per-bin magnitude is summed into a running
//      accumulator across every block seen during the requested
//      duration, the same spectral-averaging idea as Welch's method --
//      it both covers the whole requested duration from many small FFTs
//      (a single FFT spanning multiple seconds at 1.28MHz would need
//      millions of samples, far past this chip's RAM) and improves SNR
//      against sigma-delta quantization noise.
//   3. Report: once the duration elapses, the averaged spectrum is
//      scanned for the top N bins (by magnitude, above the caller's
//      threshold) and reported as bin*FFTSCAN_FS_HZ/FFTSCAN_N frequencies.
//
// This runs cooperatively: pdm_fft_scan_feed() is called from pdm_mic.c's
// pdm_process_buffer(), which already runs via later() rather than at
// interrupt level (see that file's own header comment for why). Each
// 4096-point FFT costs roughly 10ms of CPU on this chip -- longer than
// the 3.2ms of audio it covers, so under live load this falls behind and
// simply processes fewer blocks than it theoretically could (weaker
// averaging, not a correctness problem: the same single-buffer-pending
// drop pattern pdm_mic.c's own ISR already uses). 10ms is still trivial
// next to the 3000ms watchdog timeout, so it's not a watchdog risk.

#include <string.h>
#include "pdm_fft_scan.h"
#include "tea.h"
#include "clocks.h"

#include "fftscan_tables.h"

#define FFTSCAN_N 4096
#define FFTSCAN_HALF (FFTSCAN_N / 2)
// pdm_mic.c's PDM_CLK_HZ -- the FFT runs directly on the raw sampled
// bitstream, no decimation. Kept as its own literal (not an #include of
// pdm_mic.c's private #define) for the same reason pdm_dtmf.c/voice_cmd.c
// each keep their own decimation constant; must be hand-updated alongside
// PDM_CLK_HZ itself (was 1280000 when PDM_CLK_HZ was 1.28MHz -- missed in
// the first pass of the 2.56MHz clock change, which silently made every
// reported peak frequency here read exactly half its true value).
#define FFTSCAN_FS_HZ 2560000

#define FFTSCAN_MAX_RESULTS 32

// Sigma-delta noise shaping pushes quantization noise up to high
// frequencies by design (confirmed repeatedly this session, both on the
// host-side FFT and here) -- it dominates the spectrum well above any
// real audio content, which tops out around 8kHz for voice/most sound.
// Without this cap the peak-finder below just reports the noise shelf
// (seen directly: a first version of this scan, with no cap, reported
// "peaks" at 250-280kHz). FFTSCAN_AUDIO_MAX_BIN is the last bin still
// under 8000Hz: floor(8000 / (FFTSCAN_FS_HZ/FFTSCAN_N)) = floor(8000*4096/2560000) = 12.
#define FFTSCAN_AUDIO_MAX_BIN 12

static volatile bool fftscan_active = false;
static volatile bool fftscan_done = false;
static uint32_t fftscan_total_ms;
static uint32_t fftscan_start_ms;
static uint32_t fftscan_n_max;
static uint32_t fftscan_x_thresh;

static int16_t fftscan_block_buf[FFTSCAN_N];
static uint32_t fftscan_block_fill = 0;

static uint32_t fftscan_mag_accum[FFTSCAN_HALF + 1];
static uint32_t fftscan_blocks_done = 0;

static uint32_t fftscan_result_freq[FFTSCAN_MAX_RESULTS];
static uint32_t fftscan_result_mag[FFTSCAN_MAX_RESULTS];
static uint32_t fftscan_result_count = 0;

// Working buffers for the FFT itself -- int32 throughout (not the Q15
// int16 the twiddle/window tables use) because a radix-2 FFT's magnitude
// can grow by roughly 2x per stage in the worst case; after 12 stages
// (log2(4096)) that would overflow int16 long before overflowing int32.
static int32_t fftscan_real[FFTSCAN_N];
static int32_t fftscan_imag[FFTSCAN_N];

static uint32_t isqrt_u64(uint64_t v) {
    if (v == 0) return 0;
    uint64_t r = 1;
    while ((r * r) <= v) r <<= 1; // find an upper bound power of 2
    uint64_t lo = 0, hi = r;
    while (lo < hi) {
        uint64_t mid = (lo + hi + 1) / 2;
        if (mid <= v / mid) lo = mid; else hi = mid - 1;
    }
    return (uint32_t)lo;
}

static void fftscan_fft(void) {
    // Bit-reversal permutation (standard in-place radix-2 DIT setup).
    for (int i = 1, j = 0; i < FFTSCAN_N; i++) {
        int bit = FFTSCAN_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            int32_t tr = fftscan_real[i]; fftscan_real[i] = fftscan_real[j]; fftscan_real[j] = tr;
            int32_t ti = fftscan_imag[i]; fftscan_imag[i] = fftscan_imag[j]; fftscan_imag[j] = ti;
        }
    }
    // Butterfly stages. tw_idx*step walks the N/2-entry twiddle table at
    // the stride this stage's sub-FFT size needs.
    for (int len = 2; len <= FFTSCAN_N; len <<= 1) {
        int half = len >> 1;
        int step = FFTSCAN_N / len;
        for (int i = 0; i < FFTSCAN_N; i += len) {
            for (int k = 0; k < half; k++) {
                int tw_idx = k * step;
                int32_t wc = fftscan_twiddle_cos[tw_idx];
                int32_t ws = fftscan_twiddle_sin[tw_idx];
                int idx_e = i + k;
                int idx_o = i + k + half;
                int32_t or_ = fftscan_real[idx_o], oi = fftscan_imag[idx_o];
                // Complex multiply in Q15: (or+j*oi)*(wc+j*ws) >> 15.
                // int64 intermediate avoids overflow once or_/oi have
                // grown across several stages.
                int32_t tre = (int32_t)(((int64_t)wc * or_ - (int64_t)ws * oi) >> 15);
                int32_t tim = (int32_t)(((int64_t)wc * oi + (int64_t)ws * or_) >> 15);
                int32_t er = fftscan_real[idx_e], ei = fftscan_imag[idx_e];
                fftscan_real[idx_e] = er + tre;
                fftscan_imag[idx_e] = ei + tim;
                fftscan_real[idx_o] = er - tre;
                fftscan_imag[idx_o] = ei - tim;
            }
        }
    }
}

static void fftscan_process_block(void) {
    for (int i = 0; i < FFTSCAN_N; i++) {
        int32_t windowed = (int32_t)(((int64_t)fftscan_block_buf[i] * fftscan_window[i]) >> 15);
        fftscan_real[i] = windowed;
        fftscan_imag[i] = 0;
    }
    fftscan_fft();
    // Real input -> conjugate-symmetric output; only bins 0..N/2 carry
    // independent information.
    for (int k = 0; k <= FFTSCAN_HALF; k++) {
        int64_t re = fftscan_real[k], im = fftscan_imag[k];
        uint32_t mag = isqrt_u64((uint64_t)(re * re + im * im));
        fftscan_mag_accum[k] += mag;
    }
    fftscan_blocks_done++;
}

static void fftscan_finish(void) {
    fftscan_active = false;

    uint32_t avg[FFTSCAN_HALF + 1];
    uint32_t blocks = fftscan_blocks_done ? fftscan_blocks_done : 1;
    for (int k = 0; k <= FFTSCAN_HALF; k++) {
        avg[k] = fftscan_mag_accum[k] / blocks;
    }

    uint32_t n_max = fftscan_n_max;
    if (n_max > FFTSCAN_MAX_RESULTS) n_max = FFTSCAN_MAX_RESULTS;

    // Simple repeated-max selection restricted to bins 2..AUDIO_MAX_BIN:
    // bins 0/1 carry DC/near-DC leakage, and everything above AUDIO_MAX_BIN
    // is the quantization-noise shelf (see that define's comment), not
    // acoustic content. n_max is small (a handful of peaks), so an
    // O(bins * n_max) scan is plenty cheap against this ~24-bin range.
    uint32_t count = 0;
    static bool used[FFTSCAN_HALF + 1];
    memset(used, 0, sizeof(used));
    for (uint32_t pick = 0; pick < n_max; pick++) {
        int best_k = -1;
        uint32_t best_mag = 0;
        for (int k = 2; k <= FFTSCAN_AUDIO_MAX_BIN; k++) {
            if (used[k]) continue;
            if (avg[k] > best_mag) { best_mag = avg[k]; best_k = k; }
        }
        if (best_k < 0 || best_mag <= fftscan_x_thresh) break;
        used[best_k] = true;
        fftscan_result_freq[count] = ((uint32_t)best_k * FFTSCAN_FS_HZ) / FFTSCAN_N;
        fftscan_result_mag[count] = best_mag;
        count++;
    }
    fftscan_result_count = count;
    fftscan_done = true;
}

void pdm_mic_fft_scan_start(uint32_t seconds, uint32_t n_max, uint32_t x_thresh) {
    if (seconds < 1) seconds = 1;
    if (n_max < 1) n_max = 1;

    fftscan_active = false; // stop any in-progress scan before resetting state
    fftscan_done = false;
    fftscan_total_ms = seconds * 1000u;
    fftscan_n_max = n_max;
    fftscan_x_thresh = x_thresh;
    fftscan_start_ms = to_msec(get_ticks());

    fftscan_block_fill = 0;
    fftscan_blocks_done = 0;
    memset(fftscan_mag_accum, 0, sizeof(fftscan_mag_accum));
    fftscan_result_count = 0;

    fftscan_active = true;
}

bool pdm_mic_fft_scan_ready(uint32_t *elapsed_ms, uint32_t *total_ms) {
    *total_ms = fftscan_total_ms;
    if (fftscan_done) {
        *elapsed_ms = fftscan_total_ms;
        return true;
    }
    uint32_t elapsed = fftscan_active ? (to_msec(get_ticks()) - fftscan_start_ms) : 0;
    *elapsed_ms = elapsed;
    return false;
}

uint32_t pdm_mic_fft_scan_result_count(void) { return fftscan_result_count; }
uint32_t pdm_mic_fft_scan_result_freq_hz(uint32_t i) { return fftscan_result_freq[i]; }
uint32_t pdm_mic_fft_scan_result_mag(uint32_t i) { return fftscan_result_mag[i]; }

void pdm_fft_scan_feed(const uint8_t *buf, int n_bytes) {
    if (!fftscan_active) return;

    for (int i = 0; i < n_bytes; i++) {
        uint8_t byte = buf[i];
        // MSB-first = chronological (oldest..newest), the same bit-order
        // convention pdm_mic.c's own FFT capture and the host-side script
        // use (confirmed via the loopback test earlier this session).
        // Scaled to +-16384 (not just +-1) for decent fixed-point
        // headroom through the window multiply and FFT stages.
        for (int b = 7; b >= 0; b--) {
            int bit = (byte >> b) & 1;
            fftscan_block_buf[fftscan_block_fill++] = bit ? 16384 : -16384;
            if (fftscan_block_fill >= FFTSCAN_N) {
                fftscan_process_block();
                fftscan_block_fill = 0;
            }
        }
    }

    if (to_msec(get_ticks()) - fftscan_start_ms >= fftscan_total_ms) {
        fftscan_finish();
    }
}
