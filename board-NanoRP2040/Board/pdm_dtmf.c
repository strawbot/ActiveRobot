// pdm_dtmf.c — continuous on-device DTMF (touchtone) decoder over the raw
// PDM bitstream pdm_mic.c captures.
//
// First version of this file ran 8 Goertzel filters directly on the raw
// 1.28MHz bitstream (needing a delta=2-2*cos(w) reformulation, since w is
// tiny at that rate and 2*cos(w) alone has no spare fixed-point precision
// to distinguish 697Hz from 770Hz). It worked in Python simulation but
// not on the real mic: every filter's reading scaled with overall
// loudness rather than with its own target frequency, the same shape
// repeating across completely independent readings regardless of which
// digit was held. Root cause, confirmed by reading a known-working
// reference implementation (earlephilhower/arduino-pico's PDM library,
// which wraps ST's OpenPDMFilter): running Goertzel (or any frequency
// comparison) directly on raw PDM bits skips the anti-aliasing step a
// real PDM-to-PCM decimator always does, so sigma-delta quantization
// noise aliases back into the audio band in a way that scales with
// overall signal energy, swamping genuine frequency selectivity before
// Goertzel ever sees it. The fix is this file's real subject: a proper
// decimation filter first, then Goertzel on the resulting clean PCM.
//
// Decimation: a 4th-order CIC (cascaded integrator-comb) filter (upgraded
// from 3rd-order this session -- see pdm_dtmf_feed's own comment for why),
// the efficient-to-compute equivalent of convolving with a 4-stage boxcar
// (sinc^4) kernel -- the 3rd-order version exactly matched the filter
// OpenPDMFilter.c uses (it builds the sinc^3 kernel by explicit
// convolution; CIC gets the identical result from pure adds/subtracts, no
// multiplies, which is why it's the normal choice for this on hardware
// with no DSP unit); the 4th stage trades a bit more of that for sharper
// stopband rejection. Four integrators run continuously at the raw PDM bit
// rate (i1 += x; i2 += i1; i3 += i2; i4 += i3, with x = +-1); every
// PDM_CIC_DECIM raw bits, i4 is sampled and run through four comb/
// difference stages at the decimated rate, giving one output every
// PDM_CIC_DECIM bits -- PDM_PCM_FS = PDM_CLK_HZ/PDM_CIC_DECIM. The
// integrators are plain uint32_t and never reset: CIC relies on wraparound
// arithmetic being well-defined (unsigned overflow in C is, unlike
// signed), and the comb stages' *differences* come out correct regardless
// of how many times the integrators have wrapped, which is the standard
// reason CIC filters are built this way instead of needing wide
// accumulators sized for the whole runtime.
//
// A single-pole DC blocker (y[n] = x[n] - x[n-1] + 0.995*y[n-1]) removes
// the small residual bias (this mic's raw bitstream measured ~49.8%
// ones, not exactly 50%, elsewhere this session) before Goertzel, same
// idea as OpenPDMFilter's own HP_HZ=10 stage.
//
// Goertzel now runs on this clean 16kHz PCM, not raw bits, which changes
// two things for the better: w=2*pi*f/16000 is a substantial, well-
// resolved angle for all 8 DTMF frequencies, so the plain fixed-point
// 2*cos(w) coefficient (Q15) distinguishes them fine -- no delta
// reformulation needed, simpler code. And DTMF_N (resolution) only needs
// 640 samples (40ms @ 16kHz) instead of 51200 raw bits for the same 25Hz
// resolution, so the per-sample recurrence -- now needing an int64
// multiply, since the coefficient is a full Q15 value near 2.0 rather
// than a small delta -- runs 80x less often than before, more than
// paying for the costlier arithmetic.
//
// Verified in Python simulation first (same lesson as last time): a
// 697Hz tone's own filter beats every other filter's by 600-2500x, and
// -- the thing the raw-bit version got backwards -- that ratio *improves*
// at higher signal amplitude rather than degrading, confirming the
// anti-aliasing actually fixed the loudness-scaling problem rather than
// just hiding it.
//
// Standard keypad layout (see pdm_dtmf.h) decoded from the strongest row
// tone + strongest column tone, normalized against each filter's own
// calibrated quiet-room baseline (pdm_dtmf_calibrate_start) -- kept from
// the previous version since it's cheap and still a reasonable safety
// margin, even though the CIC fix may have made raw-magnitude comparison
// viable on its own. DTMF_NORM_ABS_THRESH/DTMF_DISCRIM_RATIO_* are still
// placeholders meant to be read off pdm_dtmf_level's live numbers and
// tuned against a real source. A digit is only queued once two
// consecutive ~40ms blocks agree (debounce) and it differs from the last
// confirmed digit (so a held tone doesn't repeat).

#include <string.h>
#include "pdm_dtmf.h"
#include "tea.h"
#include "pdm_cic_lut.h"
#include "clocks.h"

// 2.56MHz (pdm_mic.c's PDM_CLK_HZ) / 160 = 16000Hz exactly -- decimation
// doubled alongside PDM_CLK_HZ's own doubling (see pdm_mic.c's header) to
// keep this exact output rate, which the Goertzel coefficients/DTMF_N
// below are tuned for. No gain-shift change needed here (unlike
// voice_cmd.c's own copy of this decimator): DTMF decoding compares
// against a freshly-calibrated baseline (dtmf-calibrate), which absorbs
// the resulting 2^3=8x absolute gain increase automatically.
#define PDM_CIC_DECIM 160
#define PDM_PCM_FS 16000
#define DTMF_N 640 // 40ms @ 16kHz, 25Hz resolution

// Row then column, see pdm_dtmf.h's keypad diagram. 2*cos(2*pi*f/16000)
// in Q15 -- plain fixed point is fine at this rate (see file header).
static const int32_t dtmf_coeff[8] = {
    63096, 62563, 61902, 61112, 58287, 56721, 54818, 52516,
};

static const char dtmf_digit_map[4][4] = {
    { '1', '2', '3', 'A' },
    { '4', '5', '6', 'B' },
    { '7', '8', '9', 'C' },
    { '*', '0', '#', 'D' },
};

// norm[f] = mag[f] * DTMF_NORM_SCALE / baseline[f] -- DTMF_NORM_SCALE
// (1000) means norm==1000 is "exactly at its own quiet baseline".
#define DTMF_NORM_SCALE 1000
// Needs real-world calibration against pdm_dtmf_level's readings -- see
// this file's header. Starting points: require at least 2x baseline, and
// the winning tone to beat the runner-up in its group by 1.5x.
#define DTMF_NORM_ABS_THRESH (2 * DTMF_NORM_SCALE)
#define DTMF_DISCRIM_RATIO_NUM 3
#define DTMF_DISCRIM_RATIO_DEN 2

// CIC4 decimator state (upgraded from CIC3 -- see pdm_dtmf_feed's comment
// below). Integrators are plain uint32_t and never reset -- see this
// file's header for why that's correct, not a bug.
static uint32_t cic_i1 = 0, cic_i2 = 0, cic_i3 = 0, cic_i4 = 0;
static uint32_t cic_raw_count = 0;
static uint32_t cic_i4_prev1 = 0;
static int32_t cic_c1_prev = 0, cic_c2_prev = 0, cic_c3_prev = 0;

// DC blocker state (operates on the decimated/combed CIC output).
static int32_t dc_prev_in = 0, dc_prev_out = 0;

// Goertzel state, now per PCM sample (not per raw bit).
static int32_t dtmf_s1[8];
static int32_t dtmf_s2[8];
static uint32_t dtmf_pcm_fill = 0;

static uint32_t dtmf_last_mag[8];
static uint32_t dtmf_last_norm[8];
static char dtmf_last_candidate = 0;

// Default baseline of 1 before any calibration has run -- harmless (just
// means every reading looks enormously "above baseline" until a real
// calibration replaces it).
static uint32_t dtmf_baseline[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };

static volatile bool dtmf_calibrating = false;
static uint64_t dtmf_calib_sum[8];
static uint32_t dtmf_calib_blocks = 0;
static uint32_t dtmf_calib_start_ms = 0;
static uint32_t dtmf_calib_total_ms = 0;

static int dtmf_pending_idx = -1;
static uint32_t dtmf_pending_count = 0;
static int dtmf_last_confirmed_idx = -1;
// Total blocks held for whichever digit is currently confirmed,
// including any single-block flickers to something else mid-press (see
// dtmf_finish_block's comment on why this is tracked separately from
// dtmf_pending_count).
static uint32_t dtmf_confirmed_hold_blocks = 0;

static char dtmf_queue[DTMF_QUEUE_CAP];
static uint32_t dtmf_queue_head = 0;
static uint32_t dtmf_queue_tail = 0;

// 40ms per block (DTMF_N/PDM_PCM_FS = 640/16000*1000) -- used to turn a
// run's block count into a real duration for pdm_dtmf_read_durations.
#define DTMF_BLOCK_MS 40

// Separate from dtmf_queue on purpose: a confirmed digit's final
// duration is only known once its run ENDS (transitions away), which
// can happen well after it was already queued/read via pdm_dtmf_read --
// updating that queue's already-drained slot in place would race
// whoever already read it. This log is append-only and only ever
// written once per digit, at the moment its run is known to be over.
typedef struct { char digit; uint32_t duration_ms; } dtmf_dur_entry_t;
static dtmf_dur_entry_t dtmf_dur_queue[DTMF_QUEUE_CAP];
static uint32_t dtmf_dur_queue_head = 0;
static uint32_t dtmf_dur_queue_tail = 0;

static void dtmf_dur_push(char digit, uint32_t duration_ms) {
    uint32_t next_tail = (dtmf_dur_queue_tail + 1) % DTMF_QUEUE_CAP;
    if (next_tail == dtmf_dur_queue_head) return; // drop if the reader's fallen behind, don't block
    dtmf_dur_queue[dtmf_dur_queue_tail].digit = digit;
    dtmf_dur_queue[dtmf_dur_queue_tail].duration_ms = duration_ms;
    dtmf_dur_queue_tail = next_tail;
}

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

// -1 if no valid digit; else 0..15 (row*4 + col) into dtmf_digit_map.
// Operates on normalized (vs-own-baseline) values, not raw magnitude.
static int dtmf_decode(const uint32_t norm[8]) {
    uint32_t best_row = 0, second_row = 0; int best_row_i = -1;
    for (int i = 0; i < 4; i++) {
        if (norm[i] > best_row) { second_row = best_row; best_row = norm[i]; best_row_i = i; }
        else if (norm[i] > second_row) { second_row = norm[i]; }
    }
    uint32_t best_col = 0, second_col = 0; int best_col_i = -1;
    for (int i = 4; i < 8; i++) {
        if (norm[i] > best_col) { second_col = best_col; best_col = norm[i]; best_col_i = i; }
        else if (norm[i] > second_col) { second_col = norm[i]; }
    }
    if (best_row_i < 0 || best_col_i < 0) return -1;
    if (best_row < DTMF_NORM_ABS_THRESH || best_col < DTMF_NORM_ABS_THRESH) return -1;
    if ((uint64_t)best_row * DTMF_DISCRIM_RATIO_DEN < (uint64_t)second_row * DTMF_DISCRIM_RATIO_NUM) return -1;
    if ((uint64_t)best_col * DTMF_DISCRIM_RATIO_DEN < (uint64_t)second_col * DTMF_DISCRIM_RATIO_NUM) return -1;
    return best_row_i * 4 + (best_col_i - 4);
}

static void dtmf_finish_block(void) {
    uint32_t mag[8];
    for (int f = 0; f < 8; f++) {
        int64_t s1 = dtmf_s1[f], s2 = dtmf_s2[f];
        // Shift right after the FIRST multiply, not after the full triple
        // product -- coeff*s1*s2 before shifting can reach ~2e20 at real
        // signal levels (s1,s2 ~tens of millions), overflowing even
        // int64 (~9.2e18). (coeff*s1)>>15 brings it back to normal scale
        // before the second multiply, matching the per-sample recurrence
        // above, which already does this correctly.
        int64_t coeff_cross = (((int64_t)dtmf_coeff[f] * s1) >> 15) * s2;
        int64_t mag2 = s1 * s1 + s2 * s2 - coeff_cross;
        if (mag2 < 0) mag2 = 0; // guard against a rounding edge case
        mag[f] = isqrt_u64((uint64_t)mag2);
        dtmf_last_mag[f] = mag[f];
    }
    memset(dtmf_s1, 0, sizeof(dtmf_s1));
    memset(dtmf_s2, 0, sizeof(dtmf_s2));

    if (dtmf_calibrating) {
        for (int f = 0; f < 8; f++) dtmf_calib_sum[f] += mag[f];
        dtmf_calib_blocks++;
        if (to_msec(get_ticks()) - dtmf_calib_start_ms >= dtmf_calib_total_ms) {
            for (int f = 0; f < 8; f++) {
                uint32_t b = (uint32_t)(dtmf_calib_sum[f] / dtmf_calib_blocks);
                dtmf_baseline[f] = b ? b : 1; // never 0 -- it's a divisor below
            }
            dtmf_calibrating = false;
            // Visible "I just measured my baseline and am trustworthy
            // now" signal -- see blink_ready's own comment. Calibration
            // only runs for a few seconds at a time and the human isn't
            // necessarily watching the serial console for it to finish.
            blink_ready(3);
        }
        return; // don't decode/debounce against a baseline that's mid-calibration
    }

    uint32_t norm[8];
    for (int f = 0; f < 8; f++) {
        norm[f] = (uint32_t)(((uint64_t)mag[f] * DTMF_NORM_SCALE) / dtmf_baseline[f]);
        dtmf_last_norm[f] = norm[f];
    }

    int idx = dtmf_decode(norm);
    dtmf_last_candidate = (idx >= 0) ? dtmf_digit_map[idx / 4][idx % 4] : 0;

    if (idx == dtmf_pending_idx) {
        dtmf_pending_count++;
    } else {
        dtmf_pending_idx = idx;
        dtmf_pending_count = 1;
    }

    // Duration tracking is intentionally decoupled from pending_idx/
    // pending_count above: pending resets on *every* change of
    // candidate, including a single-block flicker to something else
    // mid-press, which used to end-and-restart the duration count on
    // each flicker -- a real, continuously held key came back as several
    // short entries instead of one joined one. dtmf_confirmed_hold_blocks
    // instead only cares whether this block matches the digit that's
    // *already confirmed*; a flicker to a different idx just doesn't
    // increment it (doesn't reset it either), so brief noise mid-press
    // is absorbed rather than splitting the hold. It only finalizes
    // (pushed to the duration queue) on genuine confirmed silence or a
    // genuinely different digit taking over, both below.
    if (dtmf_last_confirmed_idx >= 0 && idx == dtmf_last_confirmed_idx) {
        dtmf_confirmed_hold_blocks++;
    }

    // Both thresholds are a real tradeoff, not a one-sided fix:
    // CONFIRM_DIGIT_BLOCKS (2, ~80ms) was lowered from 4 after a live
    // typed-sequence test (1924ABCD) silently dropped three quick
    // keypresses held for less than 160ms. CONFIRM_SILENCE_BLOCKS was
    // *raised* to 4 after an earlier real-mic test showed the decode
    // flickering briefly into "no digit" mid-press, which a short
    // silence threshold let prematurely reset last_confirmed,
    // re-queuing one held digit several times over -- but that same
    // 4-block requirement then blocked a *different* real scenario: three
    // quick taps of the SAME digit in a row (1,1,1) only registered two,
    // because the gap between two fast same-digit taps can be shorter
    // than 160ms too. Brought back down to 2 (~80ms, matching
    // CONFIRM_DIGIT_BLOCKS) on the theory that the sinc^3 decimator fix
    // (this file's own header) made the decode clean enough that 2
    // consecutive silent blocks -- not just 1 -- is enough margin against
    // flicker without being so slow it eats real fast-tap gaps; needs
    // re-confirming against both scenarios on real hardware before
    // trusting it. A genuinely different digit taking over still needs
    // no silence gap at all -- idx != dtmf_last_confirmed_idx alone
    // blocks a same-digit repeat there.
    #define CONFIRM_DIGIT_BLOCKS 2
    #define CONFIRM_SILENCE_BLOCKS 2
    if (idx >= 0) {
        if (dtmf_pending_count >= CONFIRM_DIGIT_BLOCKS && idx != dtmf_last_confirmed_idx) {
            // A genuinely different digit is taking over -- finalize the
            // OLD confirmed digit's total held duration first, if there
            // was one.
            if (dtmf_last_confirmed_idx >= 0) {
                dtmf_dur_push(dtmf_digit_map[dtmf_last_confirmed_idx / 4][dtmf_last_confirmed_idx % 4],
                              dtmf_confirmed_hold_blocks * DTMF_BLOCK_MS);
            }
            dtmf_confirmed_hold_blocks = dtmf_pending_count; // the blocks that led to this confirmation already happened
            uint32_t next_tail = (dtmf_queue_tail + 1) % DTMF_QUEUE_CAP;
            if (next_tail != dtmf_queue_head) { // drop if the reader's fallen behind, don't block
                dtmf_queue[dtmf_queue_tail] = dtmf_last_candidate;
                dtmf_queue_tail = next_tail;
            }
            dtmf_last_confirmed_idx = idx;
            // Visible "I'm receiving a sequence" signal -- starts the
            // fast blink on the first digit (the decoder itself has no
            // other start/stop, so this is the only observable cue a
            // human gets), extends it on every digit after, and falls
            // back to the normal heartbeat once 5s pass with no new one.
            blink_dtmf_listening(5);
        }
    } else if (dtmf_pending_count >= CONFIRM_SILENCE_BLOCKS) {
        // Genuine silence, sustained long enough to be sure -- finalize
        // whatever digit was held, if any, now that its run is truly over.
        if (dtmf_last_confirmed_idx >= 0) {
            dtmf_dur_push(dtmf_digit_map[dtmf_last_confirmed_idx / 4][dtmf_last_confirmed_idx % 4],
                          dtmf_confirmed_hold_blocks * DTMF_BLOCK_MS);
        }
        dtmf_last_confirmed_idx = -1; // silence confirmed -- the same digit can register again next press
        dtmf_confirmed_hold_blocks = 0;
    }
}

// Feeds one PCM sample (post CIC decimation + DC block) into the 8
// Goertzel filters, advancing one block when DTMF_N samples have landed.
static void dtmf_feed_pcm_sample(int32_t x) {
    for (int f = 0; f < 8; f++) {
        int64_t correction = ((int64_t)dtmf_coeff[f] * dtmf_s1[f]) >> 15;
        int32_t s = (int32_t)(x + correction - dtmf_s2[f]);
        dtmf_s2[f] = dtmf_s1[f];
        dtmf_s1[f] = s;
    }
    dtmf_pcm_fill++;
    if (dtmf_pcm_fill >= DTMF_N) {
        dtmf_finish_block();
        dtmf_pcm_fill = 0;
    }
}

void pdm_dtmf_read(char *out_digits, uint32_t max, uint32_t *out_count) {
    uint32_t n = 0;
    while (dtmf_queue_head != dtmf_queue_tail && n < max) {
        out_digits[n++] = dtmf_queue[dtmf_queue_head];
        dtmf_queue_head = (dtmf_queue_head + 1) % DTMF_QUEUE_CAP;
    }
    *out_count = n;
}

void pdm_dtmf_read_durations(char *out_digits, uint32_t *out_durations_ms, uint32_t max, uint32_t *out_count) {
    uint32_t n = 0;
    while (dtmf_dur_queue_head != dtmf_dur_queue_tail && n < max) {
        out_digits[n] = dtmf_dur_queue[dtmf_dur_queue_head].digit;
        out_durations_ms[n] = dtmf_dur_queue[dtmf_dur_queue_head].duration_ms;
        n++;
        dtmf_dur_queue_head = (dtmf_dur_queue_head + 1) % DTMF_QUEUE_CAP;
    }
    *out_count = n;
}

void pdm_dtmf_level(uint32_t out_norm[8], char *out_candidate) {
    memcpy(out_norm, dtmf_last_norm, sizeof(dtmf_last_norm));
    *out_candidate = dtmf_last_candidate;
}

void pdm_dtmf_calibrate_start(uint32_t seconds) {
    if (seconds < 1) seconds = 1;
    dtmf_calibrating = false; // stop any in-progress calibration before resetting state
    memset(dtmf_calib_sum, 0, sizeof(dtmf_calib_sum));
    dtmf_calib_blocks = 0;
    dtmf_calib_total_ms = seconds * 1000u;
    dtmf_calib_start_ms = to_msec(get_ticks());
    dtmf_calibrating = true;
}

bool pdm_dtmf_calibrating(uint32_t *elapsed_ms, uint32_t *total_ms) {
    *total_ms = dtmf_calib_total_ms;
    *elapsed_ms = dtmf_calibrating ? (to_msec(get_ticks()) - dtmf_calib_start_ms) : dtmf_calib_total_ms;
    return dtmf_calibrating;
}

void pdm_dtmf_feed(const uint8_t *buf, int n_bytes) {
    pdm_cic_lut_init();
    for (int i = 0; i < n_bytes; i++) {
        uint8_t byte = buf[i];
        // MSB-first = chronological (oldest..newest), the same bit-order
        // convention used elsewhere this session.
        {
            pdm_cic4_step_byte(&cic_i1, &cic_i2, &cic_i3, &cic_i4, byte);
            cic_raw_count += 8;
            if (cic_raw_count >= PDM_CIC_DECIM) {
                cic_raw_count = 0;
                int32_t c1 = (int32_t)(cic_i4 - cic_i4_prev1);
                cic_i4_prev1 = cic_i4;
                int32_t c2 = c1 - cic_c1_prev;
                cic_c1_prev = c1;
                int32_t c3 = c2 - cic_c2_prev;
                cic_c2_prev = c2;
                int32_t c4 = c3 - cic_c3_prev;
                cic_c3_prev = c3;

                // 4th-order upgrade (was 3rd): one more integrator/comb
                // stage for a steeper stopband rolloff against aliased
                // sigma-delta quantization noise -- see voice_cmd.c's
                // mirrored comment for the motivating measurement (this
                // session's quiet-room mic-fft-scan came back flat/
                // broadband, not shaped like real room noise).
                // Unlike voice_cmd.c, this path doesn't need a gain
                // shift for calibration purposes (dtmf-calibrate absorbs
                // any constant gain into its own baseline), but the raw
                // magnitude still needs to stay well inside int32 before
                // the Goertzel recurrence accumulates it over DTMF_N=640
                // samples -- >>7 approximates away the new order's extra
                // ~PDM_CIC_DECIM (160) gain (2^7=128 is the closer
                // power-of-2 to 160 than 2^8=256), the same "no exact
                // power-of-2 shift for a non-power-of-2 decimation
                // factor" approximation voice_cmd.c's own shifts already
                // accept.
                c4 >>= 7;

                // A CIC compensation filter ({-1,9,9,-1}/16) was tried on
                // this path too, mirroring voice_cmd.c, and reverted along
                // with it -- see voice_cmd.c's comment at the same spot.
                int32_t dc_out = c4 - dc_prev_in + (995 * dc_prev_out) / 1000;
                dc_prev_in = c4;
                dc_prev_out = dc_out;

                dtmf_feed_pcm_sample(dc_out);
            }
        }
    }
}
