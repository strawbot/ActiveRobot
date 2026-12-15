// voice_record.c -- see voice_record.h for the public API and why this
// exists.
//
// State machine, driven one 8kHz decimated PCM sample at a time via
// voice_record_feed_sample() (forwarded by voice_cmd.c, which already
// owns the CIC decimator this reuses -- no second one here):
//
//   IDLE -> CALIBRATING (~1s, measuring background energy) ->
//   WAITING (watching for the next word's onset) ->
//   CAPTURING (word in progress, watching for it to end) -> WAITING ->
//   ... -> IDLE (cycles complete, or a long enough quiet spell -> early end)
//
// Energy is the mean square of each 128-sample (16ms) hop -- same
// granularity voice_frontend.c windows at, computed independently here
// rather than reusing its private frame_energy (this module needs its
// own calibrated baseline, not voice_frontend.c's fixed VAD_THRESHOLD).
// Onset/offset both need several consecutive hops past the threshold
// (ONSET_DEBOUNCE_HOPS / OFFSET_DEBOUNCE_HOPS) before they're believed,
// same debounce idea pdm_dtmf.c uses for digit confirmation -- a single
// noisy hop shouldn't start or end a word.
//
// Front-clipping: a PREROLL_HOPS-deep ring buffer of raw PCM is kept
// running continuously during WAITING, and prepended to the capture the
// moment onset fires -- the same principle voice_frontend.c's own
// always-advancing circular spectrogram buffer already relies on (the
// 60-frame window it hands the CNN already reaches back before the VAD
// decided to trigger). Here it's done explicitly on raw PCM, since the
// goal is a clean saved clip, not a feature vector.

#include <string.h>
#include "voice_record.h"
#include "voice_frontend.h" // VOICE_HOP_SIZE
#include "fs.h"
#include "printers.h"

// Must match train_and_export_voice.py's TARGET_WORDS exactly, same
// order -- this is how a captured clip gets its label, with no per-word
// CLI round-trip: the session just expects them spoken in this sequence.
static const char *const WORDS[] = {
    "stop", "go", "left", "right", "back", "sleep", "fast", "play", "off"
};
#define NUM_WORDS (sizeof(WORDS) / sizeof(WORDS[0]))

#define PREROLL_HOPS 20       // ~320ms of pre-onset context, prepended
#define MAX_CAPTURE_HOPS 94   // ~1.5s safety cap on one word's capture
#define CALIBRATE_HOPS 62     // ~1s background-energy measurement
#define REFILL_EXTRA_HOPS 4   // ~64ms discarded after a save, beyond the preroll refill
#define ONSET_MIN_ENERGY 1500000u // absolute floor on the trigger (rms ~1200). A calibration
                                  // that lands in an unusually quiet moment (baseline 4668,
                                  // rms 68, vs ~90000 normally) put the relative threshold
                                  // below the room's real noise and the recorder "heard"
                                  // words that were not spoken. Speech here peaks at rms
                                  // 4000-10000; room noise is 300-1000.
#define ONSET_RATIO 3         // onset: energy > baseline * this
#define ONSET_DEBOUNCE_HOPS 5    // ~80ms above threshold to confirm onset: a desk tap or
                                 // button click is <50ms and used to trigger (and so
                                 // front-load) clips at the old 2 hops (~32ms)
#define OFFSET_DEBOUNCE_HOPS 19  // ~300ms below threshold to confirm word end
#define SESSION_END_HOPS 1875     // ~30s quiet between words -> end session early (8s ended a session
                                  // when the user was still reading the prompt).
#define FIRST_WORD_GRACE_HOPS 1875 // ~30s grace before the very first word only.
// Confirmed on real hardware, twice: 2s (the original value) was nowhere
// near enough, and even 8s wasn't enough for the FIRST word specifically
// -- there's a real gap between a command being issued (e.g. relayed
// through a chat message) and a human actually being in position and
// ready to speak, on top of ordinary reaction time. Once a session is
// already under way the human is actively engaged and 8s between words
// is plenty; only the first word needs the long grace period.

typedef enum { ST_IDLE, ST_CALIBRATING, ST_WAITING, ST_CAPTURING } state_t;

static state_t g_state = ST_IDLE;

static int16_t g_hop_buf[VOICE_HOP_SIZE];
static int g_hop_count = 0;

static int16_t g_preroll[PREROLL_HOPS * VOICE_HOP_SIZE];
static int g_preroll_pos = 0; // next hop slot to overwrite

static int16_t g_clip[(PREROLL_HOPS + MAX_CAPTURE_HOPS) * VOICE_HOP_SIZE];
static uint32_t g_clip_samples = 0;

static uint64_t g_calib_sum = 0;
static uint32_t g_calib_hops_done = 0;
static uint32_t g_threshold = ONSET_MIN_ENERGY; // onset/offset energy threshold, set after calibration
static uint32_t g_baseline = 1; // never 0 -- used as a divisor-adjacent threshold base

static uint32_t g_above_run = 0, g_below_run = 0;
static uint32_t g_refill = 0; // hops since the last flash save (see ST_WAITING)

static uint32_t g_target_cycles = 0;
static uint32_t g_cycle = 0, g_word_idx = 0;
static uint32_t g_saved_count = 0;

static uint32_t hop_energy(const int16_t *samples) {
    uint64_t sum = 0;
    for (int i = 0; i < VOICE_HOP_SIZE; i++) {
        int32_t s = samples[i];
        sum += (uint32_t)(s * s);
    }
    return (uint32_t)(sum / VOICE_HOP_SIZE);
}

static void build_name(char *out, const char *word, uint32_t n) {
    int i = 0;
    const char *p = "rec_";
    while (*p) out[i++] = *p++;
    while (*word) out[i++] = *word++;
    out[i++] = '_';
    out[i++] = (char)('0' + (n / 10) % 10);
    out[i++] = (char)('0' + n % 10);
    out[i] = '\0';
}

static void save_clip(void) {
    char name[FS_NAME_MAX];
    build_name(name, WORDS[g_word_idx], g_cycle);
    uint32_t length = g_clip_samples * sizeof(int16_t);

    print("voice-record: saving "); print(name);
    print(" ("); printDec(length); print(" bytes)");
    printCr();

    if (fs_write_begin(name, length) &&
        fs_write_data((const uint8_t *)g_clip, length) &&
        fs_write_end()) {
        g_saved_count++;
    } else {
        fs_write_abort();
        print("voice-record: write failed, dropped"); printCr();
    }
}

static void advance_word(void) {
    g_word_idx++;
    if (g_word_idx >= NUM_WORDS) {
        g_word_idx = 0;
        g_cycle++;
        if (g_cycle >= g_target_cycles) {
            print("voice-record: session complete, "); printDec(g_saved_count);
            print(" clips saved"); printCr();
            g_state = ST_IDLE;
            return;
        }
    }
    print("voice-record: say \""); print(WORDS[g_word_idx]); print("\" next");
    printCr();
}

static void end_session_early(void) {
    print("voice-record: long pause, ending session early, ");
    printDec(g_saved_count); print(" clips saved");
    printCr();
    g_state = ST_IDLE;
}

static void process_hop(void) {
    uint32_t energy = hop_energy(g_hop_buf);

    switch (g_state) {
    case ST_CALIBRATING:
        g_calib_sum += energy;
        g_calib_hops_done++;
        if (g_calib_hops_done >= CALIBRATE_HOPS) {
            g_baseline = (uint32_t)(g_calib_sum / g_calib_hops_done);
            if (g_baseline < 1) g_baseline = 1;
            g_threshold = g_baseline * ONSET_RATIO;
            if (g_threshold < ONSET_MIN_ENERGY) g_threshold = ONSET_MIN_ENERGY;
            print("voice-record: baseline="); printDec(g_baseline);
            print(" -- ready, say \""); print(WORDS[0]); print("\" first");
            printCr();
            g_state = ST_WAITING;
            g_above_run = 0;
            g_below_run = 0;
        }
        // Keep the preroll ring warm during calibration too, so the very
        // first word isn't front-clipped if speech starts right away.
        memcpy(&g_preroll[g_preroll_pos * VOICE_HOP_SIZE], g_hop_buf, sizeof(g_hop_buf));
        g_preroll_pos = (g_preroll_pos + 1) % PREROLL_HOPS;
        break;

    case ST_WAITING:
        memcpy(&g_preroll[g_preroll_pos * VOICE_HOP_SIZE], g_hop_buf, sizeof(g_hop_buf));
        g_preroll_pos = (g_preroll_pos + 1) % PREROLL_HOPS;

        // Right after save_clip() the sample stream has a hole (flash erase
        // parks Core0 for ~100s of ms; the PDM ring overflows) and a filter
        // transient behind it. Don't arm onset until the preroll ring holds
        // only post-hole audio: PREROLL_HOPS + a few hops to flush the transient.
        if (g_refill < PREROLL_HOPS + REFILL_EXTRA_HOPS) {
            g_refill++;
            g_above_run = 0;
            break;
        }

        if (energy > g_threshold) {
            g_above_run++;
            g_below_run = 0;
        } else {
            g_below_run++;
            g_above_run = 0;
            uint32_t limit = (g_cycle == 0 && g_word_idx == 0) ? FIRST_WORD_GRACE_HOPS : SESSION_END_HOPS;
            if (g_below_run >= limit) {
                end_session_early();
                return;
            }
        }

        if (g_above_run >= ONSET_DEBOUNCE_HOPS) {
            // Onset confirmed -- unroll the preroll ring in chronological
            // order into g_clip; switch to capturing. The ring's newest slot
            // already holds THIS hop (stored above), so it must not be
            // appended again: doing so repeated one 16ms hop at exactly the
            // 320ms splice -- an audible click in every clip.
            int r = g_preroll_pos;
            uint32_t pos = 0;
            for (int i = 0; i < PREROLL_HOPS; i++) {
                memcpy(&g_clip[pos], &g_preroll[r * VOICE_HOP_SIZE], sizeof(g_hop_buf));
                pos += VOICE_HOP_SIZE;
                r = (r + 1) % PREROLL_HOPS;
            }
            g_clip_samples = pos;
            g_above_run = 0;
            g_below_run = 0;
            g_state = ST_CAPTURING;
        }
        break;

    case ST_CAPTURING:
        if (g_clip_samples + VOICE_HOP_SIZE <= (PREROLL_HOPS + MAX_CAPTURE_HOPS) * VOICE_HOP_SIZE) {
            memcpy(&g_clip[g_clip_samples], g_hop_buf, sizeof(g_hop_buf));
            g_clip_samples += VOICE_HOP_SIZE;
        }

        if (energy > g_threshold) {
            g_below_run = 0;
        } else {
            g_below_run++;
        }

        bool capture_full = (g_clip_samples >= (PREROLL_HOPS + MAX_CAPTURE_HOPS) * VOICE_HOP_SIZE);
        if (g_below_run >= OFFSET_DEBOUNCE_HOPS || capture_full) {
            save_clip();
            g_refill = 0;
            advance_word();
            if (g_state != ST_IDLE) {
                g_state = ST_WAITING;
                g_above_run = 0;
                g_below_run = 0;
            }
        }
        break;

    case ST_IDLE:
        break;
    }
}

// Each session's clips get fresh rec_<word>_<NN> names (NN = cycle
// number), never reusing a previous session's -- so repeated test
// sessions silently filled fs's fixed-size directory (32 entries,
// confirmed on real hardware: writes started failing midway through a
// 4th cycle once the 32nd entry was taken, well before the store's raw
// byte capacity was anywhere near full). A session is meant to replace
// whatever was recorded before, not pile on top of it, so clear old
// rec_* files first. Collects names before removing any: fs_entry's
// indices can shift once an entry is deleted mid-scan.
static void clear_old_recordings(void) {
    char names[32][FS_NAME_MAX]; // 32 == fs.c's own FS_MAX_FILES (not exported)
    uint32_t count = 0;
    for (uint32_t i = 0; i < 32; i++) {
        char name[FS_NAME_MAX];
        uint32_t size;
        if (!fs_entry(i, name, &size)) break;
        if (strncmp(name, "rec_", 4) == 0) {
            strncpy(names[count], name, FS_NAME_MAX);
            count++;
        }
    }
    for (uint32_t i = 0; i < count; i++) fs_remove(names[i]);
    if (count) {
        print("voice-record: cleared "); printDec(count);
        print(" recording(s) from a previous session");
        printCr();
    }
}

void voice_record_start(uint32_t cycles) {
    if (g_state != ST_IDLE) {
        print("voice-record: a session is already running"); printCr();
        return;
    }
    if (cycles < 1) cycles = 1;
    if (cycles > 99) cycles = 99; // build_name's two digit-slots

    clear_old_recordings();

    // Confirmed on real hardware, twice: clearing old recordings isn't
    // enough on its own -- a single session with enough cycles can
    // exceed fs's fixed 32-file directory by itself (9 words x cycles,
    // plus whatever else already lives in the store), failing silently
    // partway through with no earlier warning. Cap cycles to what
    // actually fits given what's there right now, and say so up front
    // instead of letting "write failed" messages show up mid-session.
    uint32_t files = 0, max_files = 0;
    fs_stats(&files, &max_files, NULL, NULL, NULL);
    uint32_t free_slots = max_files > files ? max_files - files : 0;
    uint32_t max_cycles = free_slots / NUM_WORDS;
    if (max_cycles < 1) max_cycles = 1; // let it try anyway; save_clip's own failure print covers it
    if (cycles > max_cycles) {
        print("voice-record: only room for "); printDec(max_cycles);
        print(" cycle(s) right now ("); printDec(free_slots);
        print(" of "); printDec(max_files); print(" directory slots free) -- clamping");
        printCr();
        cycles = max_cycles;
    }

    g_target_cycles = cycles;
    g_cycle = 0;
    g_word_idx = 0;
    g_saved_count = 0;
    g_calib_sum = 0;
    g_calib_hops_done = 0;
    g_hop_count = 0;
    g_preroll_pos = 0;
    memset(g_preroll, 0, sizeof(g_preroll));

    print("voice-record: measuring background noise, stay quiet for ~1s...");
    printCr();
    g_refill = PREROLL_HOPS + REFILL_EXTRA_HOPS; // preroll was kept warm through calibration
    g_state = ST_CALIBRATING;
}

bool voice_record_active(void) {
    return g_state != ST_IDLE;
}

void voice_record_feed_sample(int16_t sample) {
    g_hop_buf[g_hop_count++] = sample;
    if (g_hop_count < VOICE_HOP_SIZE) return;
    g_hop_count = 0;
    process_hop();
}
