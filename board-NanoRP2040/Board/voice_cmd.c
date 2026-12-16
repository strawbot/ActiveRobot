// voice_cmd.c -- continuous on-device voice-command recognition.
// See voice_cmd.h for the public API and why this replaces pdm_melspec.c.
//
// Pipeline, per raw PDM byte buffer (PDM_BUF_BYTES, ~1.6ms @ 1.28MHz):
//   1. CIC4 decimate + DC-block the raw bits down to 8kHz PCM -- the exact
//      same math as pdm_dtmf.c's decimator (see that file's header), just
//      with VOICE_PDM_CIC_DECIM=160 instead of pdm_dtmf.c's 80, since
//      voice_frontend.c / the trained voice_model_weights.h assume 8kHz
//      (1.28MHz/160 = 8000Hz exactly), not pdm_dtmf.c's 16kHz. Deliberately
//      a separate decimator instance rather than downsampling pdm_dtmf.c's
//      16kHz output by 2 or sharing its state -- same ~15-lines-of-stable-
//      math reasoning pdm_melspec.c's own (now removed) header gave for
//      why it didn't share pdm_dtmf.c's decimator either.
//   2. Collect decimated samples into 128-sample (16ms @ 8kHz) blocks and
//      hand each one to voice_frontend_push_samples() (Core0) -- it owns
//      windowing, FFT, mel filterbank, VAD gate, and the 60-frame
//      spectrogram buffer.
//   3. When push_samples reports a full window ready, copy it into
//      g_spec_for_core1 and dispatch core1_voice_infer_action to Core1 via
//      the existing multicore FIFO (same action-dispatch mechanism
//      Board/fs_hw_flash.c uses for flash ops) -- but, unlike that module,
//      Core0 does NOT block waiting for it: inference touches no shared
//      hardware Core0 needs, so there is nothing to park Core0 out of.
//      Core1 just runs it whenever it gets to the FIFO pop and writes the
//      result into g_last_cmd/g_last_score/g_result_pending, all plain
//      static state -- safe as a single-producer (Core1) /
//      single-consumer (Core0, via voice_cmd_feed's own poll below)
//      handoff because Core0 never writes those fields and Core1 never
//      reads them.
//   4. Core0 polls g_result_pending once per call (cheap) and prints any
//      newly-landed result immediately -- this is what makes recognition
//      visible "in real time" rather than only on an explicit CLI word.
//
// Tone/voice gating: confirmed on real hardware that DTMF tones were
// getting fed straight into the CNN and misread as voice commands --
// unsurprising, since step 2's VAD gate only looks at raw energy, which a
// tone has plenty of. Rather than trying to separate "tone-like" from
// "voice-like" samples before they reach either decoder, both decoders
// keep seeing every sample (pdm_dtmf_feed already runs unconditionally,
// in parallel, from pdm_mic.c) and this file instead asks pdm_dtmf.c's
// own per-block Goertzel reading (pdm_dtmf_level, already computed every
// ~40ms regardless of whether this file calls it) whether a tone showed
// up anywhere within the CNN's current 60-frame (960ms) window, and
// drops that window instead of dispatching it to Core1 if so. Needs
// dtmf-calibrate to have been run at least once -- pdm_dtmf_level's own
// header says its readings (and thus its candidate digit) are
// "meaningless before the first calibration".

#include <string.h>
#include "voice_cmd.h"
#include "voice_frontend.h"
#include "voice_infer.h"
#include "pdm_dtmf.h"
#include "pdm_cic_lut.h"
#include "voice_record.h"
#include "pdm_stream.h"
#include "fs_xfer.h"
#include "multicore.h"
#include "printers.h"
#include "clocks.h"
#include "project_defs.h"   // ONE_SECOND

// 2.56MHz (pdm_mic.c's PDM_CLK_HZ) / 320 = 8000Hz exactly -- half
// pdm_dtmf.c's 16kHz, matching train_and_export_voice.py's SAMPLE_RATE.
// Decimation doubled alongside PDM_CLK_HZ's own doubling (see pdm_mic.c's
// header) to keep this exact output rate, so none of voice_frontend.c,
// voice_infer.c, or the trained voice_model_weights.h need to change.
#define VOICE_PDM_CIC_DECIM 320

// CIC4 decimator state (upgraded from CIC3 -- see the extra integrator/
// comb stage and the shift comment in voice_cmd_feed below) -- integrators
// are plain uint32_t and never reset, same reasoning as pdm_dtmf.c's
// identical fields.
static uint32_t cic_i1 = 0, cic_i2 = 0, cic_i3 = 0, cic_i4 = 0;
static uint32_t cic_raw_count = 0;
static uint32_t cic_i4_prev1 = 0;
static int32_t cic_c1_prev = 0, cic_c2_prev = 0, cic_c3_prev = 0;
static int32_t dc_prev_in = 0, dc_prev_out = 0;

// 120 Hz mains-hum notch (2nd-order IIR, fs=8 kHz, r=0.98 => ~50 Hz wide).
// Measured: the room's 120 Hz buzz (and weaker 240/360 harmonics) is the
// dominant in-band signal in a quiet recording, same on the laptop mic, so
// it is acoustic/mains pickup, not board noise. Q14 coefficients; state is
// kept in Q8 so the high-Q feedback doesn't limit-cycle on truncation.
#define NOTCH_A   32622   //  2cos(w)        * 2^14, w = 2*pi*120/8000
#define NOTCH_B1  31970   //  2r*cos(w)      * 2^14
#define NOTCH_B2  15735   //  r^2            * 2^14
static int32_t nx1 = 0, nx2 = 0;           // input history, Q0
static int32_t ny1 = 0, ny2 = 0;           // output history, Q8

static int32_t hum_notch(int32_t x) {
    int64_t acc = ((int64_t)x << 14) - (int64_t)nx1 * NOTCH_A + ((int64_t)nx2 << 14);
    acc = (acc >> 6)                       // numerator Q14 -> Q8
        + (((int64_t)ny1 * NOTCH_B1 - (int64_t)ny2 * NOTCH_B2) >> 14);
    nx2 = nx1; nx1 = x;
    ny2 = ny1; ny1 = (int32_t)acc;
    return (int32_t)(acc >> 8);
}

static voice_frontend_t g_fe;
static bool g_initialized = false;

static int16_t g_pcm_block[VOICE_HOP_SIZE];
static int g_pcm_block_count = 0;

// Single-slot handoff to Core1 -- safe without a lock: Core0 only writes
// it (right before dispatching the action that lets Core1 read it), and
// the next write can only happen a full ~581ms-speech-window later (see
// voice_frontend.c's VAD gate), long after any plausible inference time.
static int8_t g_spec_for_core1[VOICE_NUM_FRAMES][VOICE_NUM_MELS];

static volatile bool g_result_pending = false; // one-shot: cleared after auto-print
static voice_cmd_t g_last_cmd = VOICE_CMD_SILENCE;
static int32_t g_last_score = 0;

// Ambient noise crossing the VAD threshold periodically gets classified
// (correctly) as SILENCE, but still auto-printed every time -- noisy over
// a long test session. On by default (unchanged prior behavior); turn
// off via voice_cmd_set_report_silence(false) / the voice-report-silence
// CLI word. Never suppresses voice_last_cli's on-demand read, only the
// automatic print below.
static bool g_report_silence = true;

// Confidence filter. voice_infer_run() reports how far the winning class beat
// the runner-up (INT8 output units). Stray answers -- a noise burst or a word's
// tail classified as some word -- win narrowly; real words usually win by 25-60.
// Measured on 45 prompts: right answers 6..60, wrong/stray 8..22, so any cutoff
// trades a few missed words for fewer wrong ones. A window below the cutoff is
// printed as "voice: unsure" and does NOT count as heard (no blink, no command).
// Tune live with the voice-min-margin CLI word; 0 (the default) turns the filter off.
static int32_t g_min_margin = 0;   // OFF: at 15 it dropped as many real words as strays (45 prompts: 36/45 vs 42/45 unfiltered)

// Wake name. After g_arm_seconds without a name or an accepted command the robot falls back to
// listening for its name (VOICE_CMD_MARVIN) only: every other word is printed as "ignored" and
// does nothing. Hearing the name arms it for g_arm_seconds, and each accepted command
// restarts that timer. STOP is always accepted (a false stop is harmless, a missed one is not).
// g_arm_seconds = 0 turns the name requirement off (always armed), as before.
static uint32_t g_arm_seconds = 8;
static Long g_armed_until = 0;      // get_ticks() deadline of the armed period
static bool g_was_armed = false;    // so the fall-back is announced once

static bool is_armed(void) {
    // Long is unsigned: take the difference as signed or it stays "positive" forever after the deadline.
    return g_arm_seconds == 0 || (g_armed_until != 0 && (int32_t)(g_armed_until - get_ticks()) > 0);
}

static void arm_now(void) {
    g_armed_until = get_ticks() + (Long)g_arm_seconds * ONE_SECOND;
    g_was_armed = true;
}

// Deaf mode: while off, recognition results are dropped -- nothing printed,
// no blink, no command -- so the room can talk freely. The frontend keeps
// running (a result is still computed), only the reporting is muted.
static bool g_listening = true;
void voice_cmd_set_listening(bool on) { g_listening = on; }
bool voice_cmd_get_listening(void) { return g_listening; }

// Tone-vs-voice gate: a window whose tone score reached TONE_WINDOW_SCORE at
// any point while it was being collected is a tone, not a word, and is not
// classified. The score is per 16 ms hop (see the update in feed_pcm_sample).
static int g_tone_score = 0;  // +1 per hop whose Goertzel reading decodes to a tone, -1 otherwise (floor 0)
static int g_tone_peak = 0;   // highest g_tone_score since the last window completed
#define TONE_WINDOW_SCORE 15  // peak at/over this = a sustained tone (~240 ms net), not speech

// Runs on Core1 (popped off the FIFO by core1_entry() in main.c).
static void core1_voice_infer_action(void) {
    int32_t score;
    voice_cmd_t cmd = voice_infer_run(g_spec_for_core1, &score);
    g_last_cmd = cmd;
    g_last_score = score;
    g_result_pending = true;
}

void voice_cmd_init(void) {
    if (g_initialized) return;
    voice_frontend_init(&g_fe);
    g_initialized = true;
}

static void feed_pcm_sample(int16_t sample) {
    pdm_stream_feed_sample(sample); // no-op unless mic-stream is on; sees every sample, recording or not
    // While a voice-record session is running, give it every sample and
    // suspend normal recognition entirely -- otherwise the live CNN
    // would also fire on the very words being recorded for training,
    // cluttering the recording session's own progress prints.
    if (voice_record_active()) {
        voice_record_feed_sample(sample);
        return;
    }

    g_pcm_block[g_pcm_block_count++] = sample;
    if (g_pcm_block_count < VOICE_HOP_SIZE) return;
    g_pcm_block_count = 0;

    // One hop (16ms) of real time just elapsed -- age the tone-recency
    // counter, then check whether THIS block's raw Goertzel reading
    // decodes to a tone (not debounced; a live snapshot is exactly what
    // this needs, see pdm_dtmf_level's own doc comment).
    uint32_t dtmf_norm[8];
    char dtmf_candidate;
    pdm_dtmf_level(dtmf_norm, &dtmf_candidate);
    // Speech brushes DTMF frequencies for a hop or two now and then (the old
    // "any tone in the last 60 hops" rule dropped every spoken word); a real
    // tone holds for many hops in a row, which the running score separates.
    if (dtmf_candidate != 0) { if (g_tone_score < 100) g_tone_score++; }
    else if (g_tone_score > 0) g_tone_score--;
    if (g_tone_score > g_tone_peak) g_tone_peak = g_tone_score;

    if (voice_frontend_push_samples(&g_fe, g_pcm_block, g_spec_for_core1)) {
        pdm_stream_offer_spec(&g_spec_for_core1[0][0], VOICE_NUM_FRAMES, VOICE_NUM_MELS);
        bool tone_window = g_tone_peak >= TONE_WINDOW_SCORE;
        g_tone_peak = g_tone_score;
        if (tone_window) {
            // Confirmed on real hardware: this print (and "voice: heard
            // ..." below) shares emitq with fs_xfer.c's YMODEM protocol
            // bytes, with no mutual exclusion between them -- one of
            // these landing mid-block corrupts an in-progress transfer.
            // Recognition keeps running either way; only the print is
            // suppressed, since the CNN result itself is harmless.
            if (!fs_xfer_rx_active()) { print("voice: window dropped (tone present)"); printCr(); }
        } else {
            multicore_fifo_push_blocking((uint32_t)core1_voice_infer_action);
        }
    }
}

void voice_cmd_feed(const uint8_t *buf, int n_bytes) {
    voice_cmd_init();
    pdm_cic_lut_init();

    for (int i = 0; i < n_bytes; i++) {
        uint8_t byte = buf[i];
        // MSB-first = chronological, same convention as pdm_dtmf_feed.
        {
            pdm_cic4_step_byte(&cic_i1, &cic_i2, &cic_i3, &cic_i4, byte);
            cic_raw_count += 8;
            if (cic_raw_count >= VOICE_PDM_CIC_DECIM) {
                cic_raw_count = 0;
                int32_t c1 = (int32_t)(cic_i4 - cic_i4_prev1);
                cic_i4_prev1 = cic_i4;
                int32_t c2 = c1 - cic_c1_prev;
                cic_c1_prev = c1;
                int32_t c3 = c2 - cic_c2_prev;
                cic_c2_prev = c2;
                int32_t c4 = c3 - cic_c3_prev;
                cic_c3_prev = c3;

                // A CIC's gain scales as (decimation factor)^order. This
                // was a 3rd-order filter; the quiet-room on-device FFT
                // scan this session (mic-fft-scan) came back nearly FLAT
                // from 1.25-7.5kHz, the signature of insufficiently-
                // rejected sigma-delta quantization noise rather than
                // real (low-frequency-weighted) room acoustic noise --
                // pdm_dtmf.c's own header already named a sharper
                // decimator as the lever for exactly this. Added a 4th
                // integrator/comb stage (cic_i4/cic_c3_prev above) for a
                // steeper stopband rolloff, same sinc^N-kernel reasoning
                // as the original CIC3 choice.
                //
                // Shift: was >>6, composed of two independent 2^3=8x
                // factors (the dtmf-relative decimation-doubling, and the
                // PDM_CLK_HZ doubling -- see the prior version of this
                // comment, preserved in git history). The new 4th order
                // adds one more full factor of VOICE_PDM_CIC_DECIM (320)
                // to the gain on top of those, i.e. ~2^8.32 -- >>8
                // approximates it (320/256=1.25x over, vs 320/512=0.625x
                // under for >>9; closer multiplicatively). Combined: >>14.
                // Verified on real hardware afterward: a pulled "stop"
                // clip peaked at 15170/32767 (~46% of full scale), no
                // rail-clipping. THAT PEAK WAS MOSTLY DROPPED-BUFFER CLICKS
                // (see pdm_mic.c's ring); with the clicks gone the same
                // utterance peaks ~16x lower, so the shift is now 3 bits
                // less (>>11, +18 dB) was tried and clipped a loud "stop" (14% of
                // samples at the rail), and >>12 (+12 dB) still touched the rail on a loud
                // "stop", so it is >>13 (+6 dB).
                c4 >>= 13;

                // CIC compensation filter ({-1,9,9,-1}/16) was tried here
                // and reverted -- it over-boosted the high end badly
                // enough on real hardware that speech sounded "drowned
                // and abbreviated" rather than less muffled. See the
                // sweep-rig measurements before reintroducing anything
                // like it -- tune against a measured response, not a
                // textbook coefficient set applied blind.
                int32_t dc_out = c4 - dc_prev_in + (995 * dc_prev_out) / 1000;
                dc_prev_in = c4;
                dc_prev_out = dc_out;

                int32_t clipped = hum_notch(dc_out);
                if (clipped > 32767) clipped = 32767;
                if (clipped < -32768) clipped = -32768;
                feed_pcm_sample((int16_t)clipped);
            }
        }
    }

    if (g_result_pending) {
        g_result_pending = false;
        // UNKNOWN (a sound that is none of the 9 words) is "nothing heard", like SILENCE:
        // no blink, and only printed with voice-report-silence on.
        bool is_word = g_listening && g_last_cmd != VOICE_CMD_SILENCE && g_last_cmd != VOICE_CMD_UNKNOWN;
        bool unsure = is_word && g_last_score < g_min_margin;
        bool is_name = is_word && !unsure && g_last_cmd == VOICE_CMD_MARVIN;
        // A command is accepted while armed (or STOP, any time); the name always is, and arms.
        bool accepted = is_word && !unsure && (is_name || g_last_cmd == VOICE_CMD_STOP || is_armed());
        if (accepted) blink_voice_heard(is_name ? 2 : 1);
        if (g_listening && !fs_xfer_rx_active() && (g_report_silence || is_word)) {
            print(unsure ? "voice: unsure \"" : (is_word && !accepted ? "voice: ignored \"" : "voice: heard \""));
            print(VOICE_CMD_NAMES[g_last_cmd]);
            print("\" score="); printDec((uint32_t)(g_last_score < 0 ? -g_last_score : g_last_score));
            printCr();
        }
        if (accepted && (is_name || is_armed())) {      // the name arms; a command while armed keeps it armed
            bool was = g_was_armed && is_armed();
            arm_now();
            if (is_name && !was && g_arm_seconds && !fs_xfer_rx_active()) { print("voice: armed"); printCr(); }
        }
    }
    if (g_was_armed && g_arm_seconds && !is_armed()) {
        g_was_armed = false;
        if (!fs_xfer_rx_active()) { print("voice: disarmed (say the name first)"); printCr(); }
    }
}

void voice_cmd_last(voice_cmd_t *out_cmd, int32_t *out_score) {
    *out_cmd = g_last_cmd;
    *out_score = g_last_score;
}

void voice_cmd_set_arm_seconds(uint32_t seconds) {
    g_arm_seconds = seconds;
    g_armed_until = 0;
    g_was_armed = false;
}

uint32_t voice_cmd_get_arm_seconds(void) {
    return g_arm_seconds;
}

void voice_cmd_set_gate(bool on) {
    g_fe.gate_off = !on;
}

void voice_cmd_gate_stats(uint32_t *passed, uint32_t *gated) {
    *passed = g_fe.windows_passed;
    *gated = g_fe.windows_gated;
}

void voice_cmd_set_min_margin(int32_t margin) {
    g_min_margin = margin;
}

int32_t voice_cmd_get_min_margin(void) {
    return g_min_margin;
}

void voice_cmd_set_report_silence(bool on) {
    g_report_silence = on;
}
