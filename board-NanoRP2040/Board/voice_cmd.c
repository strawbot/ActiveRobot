// voice_cmd.c -- continuous on-device voice-command recognition.
// See voice_cmd.h for the public API and why this replaces pdm_melspec.c.
//
// Pipeline, per raw PDM byte buffer (PDM_BUF_BYTES, ~1.6ms @ 1.28MHz):
//   1. CIC3 decimate + DC-block the raw bits down to 8kHz PCM -- the exact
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
#include "voice_record.h"
#include "fs_xfer.h"
#include "multicore.h"
#include "printers.h"
#include "clocks.h"

// 1.28MHz (pdm_mic.c's PDM_CLK_HZ) / 160 = 8000Hz exactly -- half
// pdm_dtmf.c's 16kHz, matching train_and_export_voice.py's SAMPLE_RATE.
#define VOICE_PDM_CIC_DECIM 160

// CIC3 decimator state -- integrators are plain uint32_t and never reset,
// same reasoning as pdm_dtmf.c's identical fields.
static uint32_t cic_i1 = 0, cic_i2 = 0, cic_i3 = 0;
static uint32_t cic_raw_count = 0;
static uint32_t cic_i3_prev1 = 0;
static int32_t cic_c1_prev = 0, cic_c2_prev = 0;
static int32_t dc_prev_in = 0, dc_prev_out = 0;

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

// Hops (16ms each) since a tone last showed up in pdm_dtmf_level's
// per-block candidate -- a large sentinel means "no tone in recent
// memory". A window is treated as tone, not voice, if this is under
// VOICE_NUM_FRAMES (60) when the window completes, i.e. a tone occurred
// somewhere within the same ~960ms the CNN's spectrogram covers.
static int g_hops_since_tone = 1000;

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
    if (g_hops_since_tone < 1000) g_hops_since_tone++;
    uint32_t dtmf_norm[8];
    char dtmf_candidate;
    pdm_dtmf_level(dtmf_norm, &dtmf_candidate);
    if (dtmf_candidate != 0) g_hops_since_tone = 0;

    if (voice_frontend_push_samples(&g_fe, g_pcm_block, g_spec_for_core1)) {
        if (g_hops_since_tone < VOICE_NUM_FRAMES) {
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

    for (int i = 0; i < n_bytes; i++) {
        uint8_t byte = buf[i];
        // MSB-first = chronological, same convention as pdm_dtmf_feed.
        for (int b = 7; b >= 0; b--) {
            int32_t x = ((byte >> b) & 1) ? 1 : -1;

            cic_i1 += (uint32_t)x;
            cic_i2 += cic_i1;
            cic_i3 += cic_i2;
            cic_raw_count++;
            if (cic_raw_count >= VOICE_PDM_CIC_DECIM) {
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

                int32_t clipped = dc_out;
                if (clipped > 32767) clipped = 32767;
                if (clipped < -32768) clipped = -32768;
                feed_pcm_sample((int16_t)clipped);
            }
        }
    }

    if (g_result_pending) {
        g_result_pending = false;
        if (g_last_cmd != VOICE_CMD_SILENCE) blink_voice_heard(1);
        if (!fs_xfer_rx_active() && (g_report_silence || g_last_cmd != VOICE_CMD_SILENCE)) {
            print("voice: heard \""); print(VOICE_CMD_NAMES[g_last_cmd]);
            print("\" score="); printDec((uint32_t)(g_last_score < 0 ? -g_last_score : g_last_score));
            printCr();
        }
    }
}

void voice_cmd_last(voice_cmd_t *out_cmd, int32_t *out_score) {
    *out_cmd = g_last_cmd;
    *out_score = g_last_score;
}

void voice_cmd_set_report_silence(bool on) {
    g_report_silence = on;
}
