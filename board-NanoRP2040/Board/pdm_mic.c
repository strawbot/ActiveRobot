// pdm_mic.c — raw PDM capture from the Nano RP2040 Connect's onboard
// MP34DT06JTR MEMS microphone, via PIO + DMA. First-pass, deliberately
// scoped like rc_drive.c: prove there's a real, responsive signal path
// from the mic into firmware, not a calibrated audio pipeline.
//
// Pins (RP2040 GPIO numbers, not Arduino D-pin numbers): confirmed from
// ArduinoCore-mbed's own board variant for this exact board —
//   PDM data in : GPIO22  (pins_arduino.h: PIN_PDM_DIN  (22); variant.cpp
//                  g_APinDescription[22] = { p22, ... } // PDM DATA IN)
//   PDM clock   : GPIO23  (pins_arduino.h: PIN_PDM_CLK  (23); variant.cpp
//                  g_APinDescription[23] = { p23, ... } // PDM CLOCK)
// Cross-checks against pins already confirmed elsewhere in this board port
// (nina_spi.c's NINA_GPIO0_PIN = GPIO2, IMU IRQ = GPIO24) come from the
// same variant.cpp table and agree with it, same as this pair.
//
// Generic community PDM-on-RP2040 examples (e.g. the PIO/DMA approach in
// ArmDeveloperEcosystem/microphone-library-for-pico) default to GPIO2/
// GPIO3 for DATA/CLK — that's a different carrier board's wiring, NOT this
// one; GPIO2 here is already NINA's boot-strap pin (nina_spi.c). Only the
// PIO/DMA *technique* is borrowed from that library, not its pin numbers.
//
// Clock rate: MP34DT06J's datasheet states a ~1.2-3.25MHz normal-mode PDM
// clock range. 2.56MHz sits in the middle of it, comfortably clear of
// either edge (unlike pushing to the ~3.25MHz ceiling, which this exact
// board has already shown edge-of-spec quirks near -- see the 16kHz/-128
// note below). Generated here by a 2-instruction PIO loop (one side-set
// toggle per instruction, so one full clock period = 2 PIO cycles), with
// the SM's own clock divider computed from the real clk_sys frequency via
// clock_get_hz() rather than assuming a fixed 125MHz.
//
// 2.56MHz (double the original 1.28MHz) was chosen over other candidates
// in-range for two reasons together, not just the first:
//   1. Oversampling ratio is the primary lever on a sigma-delta/PDM mic's
//      achievable SNR -- confirmed as a real, audible problem: on-device
//      voice recordings pulled for training came back distractingly
//      "scratchy"/noisy even after the CIC gain fix (see voice_cmd.c's own
//      header). Doubling the raw bit rate while holding the decimated
//      output rate fixed (pdm_dtmf.c/voice_cmd.c's own decimation factors
//      doubled to match, below) pushes the modulator's quantization noise
//      further from the audio band before any filter has to reject it.
//   2. At clk_sys=125MHz (the unmodified pico-sdk default; confirmed no
//      override exists anywhere in this project), the PIO SM's own clock
//      divider (clk_sys / (PDM_CLK_HZ*2), since one PDM clock period is 2
//      PIO cycles) comes out to an EXACT multiple of 1/256 -- the
//      hardware's own fractional-divider resolution -- only at a handful
//      of rates in-range (1.28/1.6/2.0/2.56/3.2MHz; everything else leaves
//      a residual the divider's dithering has to average out). 2.56MHz is
//      the most aggressive of those that isn't right at the datasheet's
//      3.25MHz ceiling.
//
// PIO program and capture scheme: an exact, hardware-register-verified
// replica of Arduino's own real pdm.pio (fetched from GitHub, and
// cross-checked against a live register dump taken while their PDM.cpp was
// actually running on this same board) -- "push iffull noblock" every 8
// sampled bits (not RP2040 PIO's autopush every 32), shift LEFT, sampling
// on the push->in transition (the clock's high-to-low edge). DMA reads
// only the LOW byte of each FIFO entry (DMA_SIZE_8 at the FIFO's own
// address; little-endian, so a 1-byte read is bits 7:0) -- the fresh 8
// bits from that push. The other 24 bits of the FIFO word are stale
// leftovers from the previous 3 pushes, still sitting in the PIO shift
// register (push doesn't clear it, only resets the push-threshold
// counter); reading the full 32-bit word, as an earlier version of this
// driver did with a from-scratch 32-bit-autopush program, smears 4
// overlapping pushes together and was the actual reason every acoustic
// test came back flat no matter what clock rate, sampling edge, or pull
// resistor setting was tried. With the byte-masked scheme, an FFT of the
// captured bitstream (mic-fft-start/dump) shows a clean, repeatable peak
// at a played tone's frequency and nothing at all when quiet.
//
// Level metric: PDM is a 1-bit sigma-delta encoding — bit *density* tracks
// instantaneous amplitude, hovering near 50% at silence and swinging toward
// 0%/100% with the signal, but only once averaged over enough bits to
// cancel the sigma-delta modulator's own quantization noise. A single
// captured byte spans just ~6.25us at this clock rate — almost all
// quantization noise, no usable amplitude information on its own, which is
// why pdm_mic_read_raw_minmax's per-byte spread stays a cheap go/no-go
// number rather than the primary evidence (that's the FFT capture above).
// There's no hardware DSP/FIR support to lean on for a real decimation
// filter either: RP2040's cores are plain Cortex-M0+, no SIMD, no hardware
// MAC, not even a hardware popcount instruction (__builtin_popcount is a
// software loop here) — same reason the community reference library
// (microphone-library-for-pico) does its own decimation in plain C
// (OpenPDM2PCM), not via any peripheral. pdm_mic_read_window/read_average
// sum popcounts over a PDM_DECIMATE_WORDS-byte block (a plain boxcar/
// rectangular-tap FIR — the simplest real decimation filter there is) and
// track min/max of that block *average* instead of of individual bytes.
//
// Capture pipeline: PIO generates the mic clock (side-set on GPIO23) and
// samples GPIO22 once per clock into the ISR, manually pushing every 8
// bits (see above). A single DMA channel re-arms itself from the ISR on
// every completion, alternating between two buffers — not the two-channel
// chain_to ping-pong an earlier version of this file used. That design left
// the second channel's TRANS_COUNT never genuinely triggered (confirmed
// directly via register tests: a channel configured but never manually
// triggered reads TRANS_COUNT as 0 even though its other registers hold),
// so chaining into it ran a real 0-count "transfer" that instantly
// re-completed and chained back — a zero-time interrupt storm that starved
// TimbreOS's own run() loop (which is what pat_dog(), queued via later()
// rather than called directly, actually depends on) and tripped the
// watchdog every few seconds. Re-arming through one real, explicit trigger
// each time sidesteps the question entirely.

#include "pico.h"
#include "hardware/pio.h"
#include "hardware/dma.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"

#include "tea.h"
#include "pdm_mic.h"
#include "pdm_fft_scan.h"
#include "pdm_dtmf.h"
#include "voice_cmd.h"

#define PDM_DATA_PIN 22
#define PDM_CLK_PIN  23
// 2.0MHz (originally chosen as "comfortably mid-range" of a datasheet OCR
// read as 1.2-3.25MHz) produced real-looking, actively toggling PDM data
// with zero correlation to sound. Arduino's own RP2040 PDM.cpp derives its
// clock as sampleRate*decimation (decimation=64 once sampleRate*128*2
// exceeds 3.25MHz, true for both 16kHz and 20kHz) -- 1.024MHz at their
// default 16kHz. But Arduino's own documentation warns 16kHz produces
// stuck/invalid ("-128") readings on this exact board and recommends
// 20kHz instead, i.e. 20000*64 = 1.28MHz -- using that documented-safe
// rate rather than the one their own docs flag as buggy.
#define PDM_CLK_HZ   2560000.0f

// Each FIFO entry now carries only 8 fresh sample bits (see pdm_mic_init's
// PIO program comment), not 32 -- 256 bytes (2048 bits) was originally
// sized for a ~1.6ms-per-buffer wall-clock duration at 1.28MHz, matching
// an earlier 32-bit-word version of this driver; at the current 2.56MHz
// it's ~0.8ms per buffer instead, which only means pdm_dma_isr (and the
// later()-queued pdm_process_buffer) fires twice as often -- the
// single-pending-buffer drop-if-busy design below already tolerates that
// without changing PDM_BUF_BYTES itself.
#define PDM_BUF_BYTES 256

static bool pdm_mic_initialized = false;

static PIO pdm_pio;
static uint pdm_sm;
static int pdm_dma_chan_a;
static uint pdm_offset;

// Ring of completed buffers (replaces the old two-buffer, drop-if-busy
// scheme). Measured: the decimators + feature stage take ~0.7ms avg but up to
// ~3ms in bursts against a 0.8ms/buffer budget, and every dropped buffer is a
// time discontinuity in the audio -- an audible click, which was the "scratchy
// AM-radio" noise (impulses locked to the 2048-bit buffer joints). A ring
// absorbs the bursts; it only drops if the consumer falls >15 buffers behind.
#define PDM_RING_SLOTS 16
static uint8_t pdm_ring[PDM_RING_SLOTS][PDM_BUF_BYTES];
static volatile uint32_t pdm_ring_head = 0;    // slot the DMA is writing
static volatile uint32_t pdm_ring_tail = 0;    // oldest completed, unprocessed slot
static volatile uint32_t pdm_ring_filled = 0;  // completed, not yet processed
static volatile bool pdm_proc_queued = false;

// ~25.6ms of audio per decimated sample (4096 bytes * 8 bits / 1.28MHz) --
// long enough to average out sigma-delta quantization noise, short enough
// to still track syllable-scale amplitude changes. A plain boxcar
// (rectangular-tap) average: see this file's header comment for why nothing
// fancier is warranted (or available in hardware) for a first-pass level
// metric.
#define PDM_DECIMATE_WORDS 4096

static volatile uint32_t pdm_min_popcount = 8;
static volatile uint32_t pdm_max_popcount = 0;
static volatile uint32_t pdm_words_seen = 0;
static uint32_t pdm_block_sum = 0;
static uint32_t pdm_block_words = 0;

// Hand-built PIO program (no pioasm): one side-set bit drives PDM_CLK_PIN,
// toggled every instruction; GPIO data path for PDM_DATA_PIN is sampled by
// the "in pins, 1" instruction. Built at runtime via pio_instructions.h's
// encode helpers into a plain array, since the encode functions aren't
// constant expressions and so can't initialize a file-scope const array.
static uint16_t pdm_program_instructions[2];

// The ISR itself only acknowledges the IRQ and hands off which buffer just
// filled; the actual per-word work happens in pdm_process_buffer(), run
// cooperatively via later() rather than inline at interrupt level. Doing
// the popcount loop directly inside the ISR (an earlier version of this
// file did) starves run()'s own action queue — which is exactly what
// clocks.c's pat_dog() depends on (blink_leds() runs at true interrupt
// level via in(), but only *queues* pat_dog via later(); the real
// watchdog_update() call only happens if run() is alive to drain that
// queue) — so real capture activity was tripping the watchdog every few
// seconds even though each individual ISR call was short and bounded.
// If a second buffer completes before pdm_process_buffer() has run, the
// first buffer's pointer is simply overwritten (that window is dropped)
// rather than queuing unboundedly — acceptable for this first-pass level
// metric, not for a real audio pipeline.

// Independent of the decimated min/max tracking below: a plain running
// sum/count, for a one-shot "average popcount over exactly N bytes"
// statistical comparison (see pdm_mic_read_average/mic-average) -- a single
// clean number instead of a scope image to interpret.
static volatile uint32_t pdm_raw_sum_accum = 0;
static volatile uint32_t pdm_raw_words_accum = 0;

// Raw per-byte min/max (no averaging at all) -- a mean cancels a
// symmetric AC signal toward the same ~50% baseline regardless of
// loudness (it swings toward 0% and 100% equally), so it's mathematically
// blind to tone amplitude; this instead tracks how far any single 8-bit
// (6.25us at 1.28MHz) snapshot swings from that baseline, which an
// average, however it's windowed, cannot reveal. In practice an 8-bit
// window (3.125us at the current 2.56MHz PDM_CLK_HZ) is still far too
// short relative to an audio period to show much swing on its own -- the
// FFT capture below is the metric that actually proved this driver
// detects real sound; this is kept as a cheap go/no-go number, not the
// primary evidence.
static volatile uint32_t pdm_raw_min_popcount = 8;
static volatile uint32_t pdm_raw_max_popcount = 0;

// Raw byte capture for an external FFT -- bypasses every downstream metric
// (average, boxcar decimation, raw min/max) entirely. This is the metric
// that actually proved the driver detects real sound: an FFT of this,
// captured through the byte-masked low-byte-per-push scheme below, shows a
// clean, repeatable peak at the played tone's frequency and nothing at all
// when quiet; every other metric in this file is too coarse a statistic to
// show it. Packed 4 fresh bytes per 32-bit word (MSB-first, chronological)
// so mic-fft-dump's CLI format and the host-side FFT script don't need to
// change. 2048 words = 8192 bytes = 65536 bits = 25.6ms at the current
// 2.56MHz PDM_CLK_HZ (was 51.2ms at the original 1.28MHz) -- 39Hz
// resolution, easily enough to resolve a ~1kHz tone. Whatever reads
// mic-fft-dump's output must use PDM_CLK_HZ's current value for its own
// frequency axis, not a baked-in 1.28MHz.
#define FFT_CAPTURE_WORDS 2048
static uint32_t pdm_fft_capture[FFT_CAPTURE_WORDS];
static volatile uint32_t pdm_fft_capture_index = 0;
static volatile bool pdm_fft_capturing = false;

static volatile uint32_t pdm_stat_isr, pdm_stat_drop, pdm_stat_proc, pdm_stat_proc_max_us, pdm_stat_proc_sum_us;
static volatile uint32_t pdm_stat_t_fft, pdm_stat_t_dtmf, pdm_stat_t_voice;

static void pdm_process_one(uint8_t *buf) {
    uint32_t t0 = timer_hw->timerawl;

    if (pdm_fft_capturing) {
        uint32_t idx = pdm_fft_capture_index;
        // PDM_BUF_BYTES (256) is a multiple of 4, so each buffer packs
        // cleanly with no partial word carried across calls.
        for (int i = 0; i + 3 < PDM_BUF_BYTES && idx < FFT_CAPTURE_WORDS; i += 4, idx++) {
            uint32_t w = ((uint32_t)buf[i]     << 24) | ((uint32_t)buf[i + 1] << 16) |
                         ((uint32_t)buf[i + 2] << 8)  |  (uint32_t)buf[i + 3];
            pdm_fft_capture[idx] = w;
        }
        pdm_fft_capture_index = idx;
        if (idx >= FFT_CAPTURE_WORDS) pdm_fft_capturing = false;
    }

    // A no-op whenever mic-fft-scan hasn't been started; see
    // pdm_fft_scan.c for the on-device decimate/FFT/average/report
    // pipeline this feeds.
    uint32_t ta = timer_hw->timerawl;
    pdm_fft_scan_feed(buf, PDM_BUF_BYTES);
    uint32_t tb = timer_hw->timerawl;

    // Continuous DTMF decoder -- always running, no start/stop. See
    // pdm_dtmf.c.
    pdm_dtmf_feed(buf, PDM_BUF_BYTES);
    uint32_t tc = timer_hw->timerawl;

    // Continuous voice-command recognition -- always running, no
    // start/stop. See voice_cmd.c (supersedes the old pdm_melspec.c,
    // which did the same FFT/mel stage but with no trained model behind
    // it yet).
    voice_cmd_feed(buf, PDM_BUF_BYTES);
    uint32_t td = timer_hw->timerawl;
    pdm_stat_t_fft += tb - ta; pdm_stat_t_dtmf += tc - tb; pdm_stat_t_voice += td - tc;

    uint32_t sum = 0;
    uint32_t local_raw_min = pdm_raw_min_popcount;
    uint32_t local_raw_max = pdm_raw_max_popcount;
    for (int i = 0; i < PDM_BUF_BYTES; i++) {
        uint32_t pc = (uint32_t)__builtin_popcount(buf[i]);
        sum += pc;
        if (pc < local_raw_min) local_raw_min = pc;
        if (pc > local_raw_max) local_raw_max = pc;
    }
    pdm_raw_min_popcount = local_raw_min;
    pdm_raw_max_popcount = local_raw_max;
    pdm_block_sum += sum;
    pdm_block_words += PDM_BUF_BYTES;
    pdm_words_seen += PDM_BUF_BYTES;
    pdm_raw_sum_accum += sum;
    pdm_raw_words_accum += PDM_BUF_BYTES;

    if (pdm_block_words >= PDM_DECIMATE_WORDS) {
        uint32_t block_avg = pdm_block_sum / pdm_block_words;
        if (block_avg < pdm_min_popcount) pdm_min_popcount = block_avg;
        if (block_avg > pdm_max_popcount) pdm_max_popcount = block_avg;
        pdm_block_sum = 0;
        pdm_block_words = 0;
    }

    uint32_t dt = timer_hw->timerawl - t0;
    pdm_stat_proc++;
    pdm_stat_proc_sum_us += dt;
    if (dt > pdm_stat_proc_max_us) pdm_stat_proc_max_us = dt;
}

// Single-channel ping-pong, re-armed from the ISR on every completion,
// rather than two channels linked by chain_to. Confirmed directly (via
// register tests during bring-up) that a channel's TRANS_COUNT only
// actually latches/becomes live through a genuine trigger write — a plain,
// non-triggering configure (as an earlier two-channel chain_to design gave
// the *second* channel, since it's never manually triggered, only ever
// chain-triggered) leaves it reading 0 forever. Chaining to a channel in
// that state chain-triggers a real 0-count "transfer", which instantly
// re-completes and chain-triggers back, in a zero-time A<->B loop that
// starves run() at the interrupt level — explaining the watchdog resets
// that traced back to this driver. Re-arming through an explicit trigger
// write here, every time, sidesteps the whole question.
// Drains up to 2 completed buffers per scheduler slice (keeps run() responsive),
// re-queueing itself while more are waiting. Only one instance is ever queued.
static void pdm_process_buffer(void) {
    for (int n = 0; n < 2 && pdm_ring_filled > 0; n++) {
        pdm_process_one(pdm_ring[pdm_ring_tail]);
        pdm_ring_tail = (pdm_ring_tail + 1) % PDM_RING_SLOTS;
        uint32_t save = save_and_disable_interrupts();
        pdm_ring_filled--;
        restore_interrupts(save);
    }
    uint32_t save = save_and_disable_interrupts();
    bool more = pdm_ring_filled > 0;
    if (!more) pdm_proc_queued = false;
    restore_interrupts(save);
    if (more) later(pdm_process_buffer);
}

static volatile uint32_t pdm_isr_fifo_hist[5];

void pdm_mic_read_stage_us(uint32_t out[3]) {
    out[0] = pdm_stat_t_fft; out[1] = pdm_stat_t_dtmf; out[2] = pdm_stat_t_voice;
    pdm_stat_t_fft = pdm_stat_t_dtmf = pdm_stat_t_voice = 0;
}

void pdm_mic_read_proc_stats(uint32_t out[5]) {
    out[0] = pdm_stat_isr; out[1] = pdm_stat_drop; out[2] = pdm_stat_proc; out[3] = pdm_stat_proc_max_us; out[4] = pdm_stat_proc_sum_us;
    pdm_stat_isr = pdm_stat_drop = pdm_stat_proc = pdm_stat_proc_max_us = pdm_stat_proc_sum_us = 0;
}


void pdm_mic_read_isr_fifo_hist(uint32_t out[5]) {
    for (int i = 0; i < 5; i++) { out[i] = pdm_isr_fifo_hist[i]; pdm_isr_fifo_hist[i] = 0; }
}

static void pdm_dma_isr(void) {
    if (!dma_channel_get_irq0_status(pdm_dma_chan_a)) return;
    uint32_t lvl = pio_sm_get_rx_fifo_level(pdm_pio, pdm_sm);
    pdm_isr_fifo_hist[lvl > 4 ? 4 : lvl]++;
    dma_channel_acknowledge_irq0(pdm_dma_chan_a);

    pdm_stat_isr++;
    bool overrun = (pdm_ring_filled >= PDM_RING_SLOTS - 1);
    if (overrun) {
        pdm_stat_drop++;   // consumer hopelessly behind: rewrite this slot, losing it
    } else {
        pdm_ring_filled++;
        pdm_ring_head = (pdm_ring_head + 1) % PDM_RING_SLOTS;
    }
    dma_channel_set_write_addr(pdm_dma_chan_a, pdm_ring[pdm_ring_head], false);
    dma_channel_set_trans_count(pdm_dma_chan_a, PDM_BUF_BYTES, true);

    // later() appends to TimbreOS's fixed-depth (NUM_ACTIONS=80) action
    // queue; calling it on every IRQ can overflow it (fatal ACTION_OVERRUN),
    // so exactly one pdm_process_buffer is ever queued at a time.
    if (!overrun && !pdm_proc_queued) {
        pdm_proc_queued = true;
        later(pdm_process_buffer);
    }
}

void pdm_mic_init(void) {
    if (pdm_mic_initialized) return;

    pdm_pio = pio0;
    pdm_sm = (uint)pio_claim_unused_sm(pdm_pio, true);
    pdm_dma_chan_a = dma_claim_unused_channel(true);

    pio_gpio_init(pdm_pio, PDM_CLK_PIN);
    // Arduino's real pdm.pio source (fetched from GitHub) only calls
    // pio_gpio_init() for the clock pin -- the data pin's call is
    // deliberately commented out in their code, matched here.
    // pio_gpio_init() only changes a pin's function-select mux; PIO's
    // "in pins" read path is independent of function-select on this chip.
    pio_sm_set_consecutive_pindirs(pdm_pio, pdm_sm, PDM_CLK_PIN, 1, true);
    pio_sm_set_consecutive_pindirs(pdm_pio, pdm_sm, PDM_DATA_PIN, 1, false);
    // RP2040 GPIOs reset with an internal pull-DOWN enabled by default
    // (PADS_BANK0_GPIOn_PDE_RESET == 1). This was tried as a fix earlier,
    // on the theory that the pull-down was fighting the mic's output --
    // but a live register dump of Arduino's own running PDM.cpp (pads
    // register = 0x56, PDE bit set) confirms their driver works fine with
    // the pull-down left enabled, and they never touch it. So this call is
    // harmless but wasn't the actual bug; the real fix is the byte-masked
    // DMA read below.
    gpio_disable_pulls(PDM_DATA_PIN);

    // Exact replica of Arduino's real pdm.pio (fetched from GitHub and
    // confirmed bit-for-bit via a live register dump against their own
    // running PDM.cpp): manual "push iffull noblock" every 8 bits (not
    // autopush every 32), shift LEFT. Samples on the push->in transition
    // (clock goes high->low between the two instructions, matching
    // Arduino's own "falling edge" code comment), not the rising edge an
    // earlier version of this driver used on ST staff's advice. This
    // specific combination -- push_thresh=8 plus reading only the FRESH
    // low byte per FIFO entry below -- is what actually made the captured
    // bitstream show a real, repeatable FFT peak at a played tone's
    // frequency; a from-scratch 32-bit-autopush version of this program
    // never did, on any clock rate, edge, or pull-resistor setting tried.
    pdm_program_instructions[0] = pio_encode_push(true, false) | pio_encode_sideset(1, 1); // push iffull noblock, side 1
    pdm_program_instructions[1] = pio_encode_in(pio_pins, 1)   | pio_encode_sideset(1, 0); // in pins, 1, side 0
    struct pio_program pdm_program = {
        .instructions = pdm_program_instructions,
        .length = 2,
        .origin = -1,
    };
    uint offset = (uint)pio_add_program(pdm_pio, &pdm_program);
    pdm_offset = offset;

    pio_sm_config c = pio_get_default_sm_config();
    // pio_get_default_sm_config()'s own wrap default (wrap=31, wrap_to=0)
    // assumes a pioasm-compiled program filling that range; this hand-built
    // 2-instruction program needs its wrap pinned to just those two slots,
    // or execution falls through into whatever's left in PIO instruction
    // memory past them and stalls.
    sm_config_set_wrap(&c, offset, offset + 1);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, PDM_CLK_PIN);
    sm_config_set_in_pins(&c, PDM_DATA_PIN);
    sm_config_set_in_shift(&c, false, false, 8); // shift LEFT, no autopush, threshold 8
    sm_config_set_clkdiv(&c, (float)clock_get_hz(clk_sys) / (PDM_CLK_HZ * 2.0f));
    pio_sm_init(pdm_pio, pdm_sm, offset, &c);
    pio_sm_set_enabled(pdm_pio, pdm_sm, true);

    dma_channel_config cfg_a = dma_channel_get_default_config(pdm_dma_chan_a);
    // push_thresh=8 + shift-LEFT means each FIFO entry's fresh 8 sampled
    // bits land in the LOW byte; the upper 24 bits are stale leftovers
    // from the previous 3 pushes, still sitting in the shift register
    // (not cleared by "push"). DMA_SIZE_8 reads only that low byte at the
    // FIFO's address (little-endian: a 1-byte read of a 32-bit register
    // reads bits 7:0) -- exactly matching what Arduino's own DMA channel
    // does (confirmed via its live CTRL register: DATA_SIZE=BYTE). Reading
    // the full 32-bit word here (as this driver did before) smears 4
    // overlapping pushes together and buries any real signal in
    // autocorrelated noise -- this was the actual bug the whole session.
    channel_config_set_transfer_data_size(&cfg_a, DMA_SIZE_8);
    channel_config_set_read_increment(&cfg_a, false);
    channel_config_set_write_increment(&cfg_a, true);
    channel_config_set_dreq(&cfg_a, pio_get_dreq(pdm_pio, pdm_sm, false));
    dma_channel_configure(pdm_dma_chan_a, &cfg_a, pdm_ring[0], &pdm_pio->rxf[pdm_sm],
                           PDM_BUF_BYTES, true);

    dma_channel_set_irq0_enabled(pdm_dma_chan_a, true);
    irq_set_exclusive_handler(DMA_IRQ_0, pdm_dma_isr);
    irq_set_enabled(DMA_IRQ_0, true);

    pdm_mic_initialized = true;
}

void pdm_mic_read_window(uint32_t *out_min_popcount, uint32_t *out_max_popcount,
                          uint32_t *out_words_seen) {
    uint32_t save = save_and_disable_interrupts();
    *out_min_popcount = pdm_min_popcount;
    *out_max_popcount = pdm_max_popcount;
    *out_words_seen = pdm_words_seen;
    pdm_min_popcount = 8;
    pdm_max_popcount = 0;
    pdm_words_seen = 0;
    restore_interrupts(save);
}

// Scope mirror: GPIO22/23 (the real mic data/clock pins) are internal to
// this module -- not broken out to the Nano's header -- so they can't be
// probed directly. This runs a second, independent PIO state machine that
// reads the SAME real GPIO22 (never drives it, so it can't disturb the
// real capture SM) and echoes a clock + that same data bit onto two
// header-accessible pins, so an external scope can see a faithful (same
// rate, not phase-locked to the real capture SM, which doesn't matter for
// visually confirming the signal is real and responsive) copy of what's
// actually happening on the mic's own pins.
//   D8 (GPIO20) -- mirrored clock, matches the real PDM_CLK_HZ
//   D9 (GPIO21) -- mirrored data, the same bit the real SM is sampling
#define MIRROR_CLK_PIN  20
#define MIRROR_DATA_PIN 21

void pdm_mic_start_scope_mirror(void) {
    pdm_mic_init(); // ensure the real capture path (and pdm_pio) exists first

    uint mirror_sm = (uint)pio_claim_unused_sm(pdm_pio, true);

    pio_gpio_init(pdm_pio, MIRROR_CLK_PIN);
    pio_gpio_init(pdm_pio, MIRROR_DATA_PIN);
    pio_sm_set_consecutive_pindirs(pdm_pio, mirror_sm, MIRROR_CLK_PIN, 1, true);
    pio_sm_set_consecutive_pindirs(pdm_pio, mirror_sm, MIRROR_DATA_PIN, 1, true);

    static uint16_t mirror_instructions[2];
    // Sample the real PDM_DATA_PIN into ISR bit 0, raising the mirror
    // clock at the same time; then echo that bit straight out to
    // MIRROR_DATA_PIN via "mov pins, isr" (OUT_COUNT=1 takes only bit 0),
    // lowering the mirror clock in the same instruction. This SM's own
    // shift direction (below) is chosen independently for what "mov pins,
    // isr" needs -- it doesn't need to track whatever the real capture
    // SM's own shift/push scheme happens to be.
    mirror_instructions[0] = pio_encode_in(pio_pins, 1)         | pio_encode_sideset(1, 1);
    mirror_instructions[1] = pio_encode_mov(pio_pins, pio_isr)  | pio_encode_sideset(1, 0);
    struct pio_program mirror_program = {
        .instructions = mirror_instructions,
        .length = 2,
        .origin = -1,
    };
    uint mirror_offset = (uint)pio_add_program(pdm_pio, &mirror_program);

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, mirror_offset, mirror_offset + 1);
    sm_config_set_sideset(&c, 1, false, false);
    sm_config_set_sideset_pins(&c, MIRROR_CLK_PIN);
    sm_config_set_in_pins(&c, PDM_DATA_PIN);       // reads the REAL mic data pin
    sm_config_set_out_pins(&c, MIRROR_DATA_PIN, 1);
    // shift_right=true puts the just-sampled bit at ISR bit 0 immediately
    // (confirmed: RP2040's convention is the OPPOSITE of what the name
    // suggests -- shift_right means new bits enter at the LSB side, not
    // shift_left) -- exactly what "mov pins, isr" with OUT_COUNT=1 needs
    // to echo it in real time. No autopush: this SM never touches the RX
    // FIFO/DMA, it only drives MIRROR_DATA_PIN directly.
    sm_config_set_in_shift(&c, true, false, 32);
    sm_config_set_clkdiv(&c, (float)clock_get_hz(clk_sys) / (PDM_CLK_HZ * 2.0f));
    pio_sm_init(pdm_pio, mirror_sm, mirror_offset, &c);
    pio_sm_set_enabled(pdm_pio, mirror_sm, true);
}

// Reads and resets the plain running sum/count (see pdm_raw_sum_accum's
// comment). avg_x1000 is the mean popcount (0-8 scale) times 1000, so the
// CLI can print 3 decimal places without floating point.
void pdm_mic_read_average(uint32_t *avg_x1000, uint32_t *words) {
    uint32_t save = save_and_disable_interrupts();
    uint32_t sum = pdm_raw_sum_accum;
    uint32_t w = pdm_raw_words_accum;
    pdm_raw_sum_accum = 0;
    pdm_raw_words_accum = 0;
    restore_interrupts(save);
    *words = w;
    *avg_x1000 = w ? (uint32_t)(((uint64_t)sum * 1000u) / w) : 0;
}

// Reads and resets raw per-byte min/max (see pdm_raw_min_popcount's
// comment) -- immune to the mean-cancellation problem that makes
// pdm_mic_read_average/pdm_mic_read_window blind to a symmetric AC tone.
void pdm_mic_read_raw_minmax(uint32_t *out_min, uint32_t *out_max) {
    uint32_t save = save_and_disable_interrupts();
    *out_min = pdm_raw_min_popcount;
    *out_max = pdm_raw_max_popcount;
    pdm_raw_min_popcount = 8;
    pdm_raw_max_popcount = 0;
    restore_interrupts(save);
}

void pdm_mic_fft_start(void) {
    pdm_mic_init();
    pdm_fft_capture_index = 0;
    pdm_fft_capturing = true;
}

// Returns false (and *out_count = how far it got) if still capturing.
bool pdm_mic_fft_ready(uint32_t *out_count) {
    *out_count = pdm_fft_capture_index;
    return !pdm_fft_capturing;
}

uint32_t pdm_mic_fft_word(uint32_t index) {
    return pdm_fft_capture[index];
}
