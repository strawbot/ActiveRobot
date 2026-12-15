#ifndef PDM_MIC_H_
#define PDM_MIC_H_

#include <stdint.h>
#include <stdbool.h>

void pdm_mic_init(void);

// Snapshots the current capture window (min/max bit-popcount seen across all
// bytes since the last call, plus how many bytes were captured) and resets
// the window. See pdm_mic.c's file header for what these numbers mean and
// why popcount spread stands in for a level meter.
void pdm_mic_read_window(uint32_t *out_min_popcount, uint32_t *out_max_popcount,
                          uint32_t *out_words_seen);

// Echoes the real (internal, unprobeable) mic clock/data onto D8/D9 so an
// external scope can see them. See pdm_mic.c's own comment for details.
void pdm_mic_start_scope_mirror(void);

// RX FIFO fill level (0..4) seen at DMA-complete ISR entry, counts since last call.
void pdm_mic_read_isr_fifo_hist(uint32_t out[5]);
// {buffers completed, dropped (still pending), processed, max process us, total process us} since last call.
void pdm_mic_read_proc_stats(uint32_t out[5]);
// Total us spent in {fft-scan feed, dtmf feed, voice feed} since last call.
void pdm_mic_read_stage_us(uint32_t out[3]);

// Reads and resets a plain running mean popcount since the last call --
// avg_x1000 is the mean (0-8 scale) times 1000, for a clean quiet-vs-tone
// numeric comparison instead of a scope image.
void pdm_mic_read_average(uint32_t *avg_x1000, uint32_t *words);

// Raw per-byte min/max since the last call -- see pdm_raw_min_popcount's
// comment for why this, not an average, is the right statistic for a
// symmetric AC tone.
void pdm_mic_read_raw_minmax(uint32_t *out_min, uint32_t *out_max);

// Raw byte capture for an external FFT, bypassing every level metric. This
// is the metric that actually proved the driver detects real sound -- see
// pdm_mic.c's file header.
void pdm_mic_fft_start(void);
bool pdm_mic_fft_ready(uint32_t *out_count);
uint32_t pdm_mic_fft_word(uint32_t index);
#define PDM_FFT_CAPTURE_WORDS 2048

#endif
