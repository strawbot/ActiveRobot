// pdm_fft_scan.h — on-device frequency-peak scan over the raw PDM
// bitstream pdm_mic.c captures. See pdm_fft_scan.c's file header for how
// the decimation/FFT/averaging works.

#ifndef PDM_FFT_SCAN_H_
#define PDM_FFT_SCAN_H_

#include <stdint.h>
#include <stdbool.h>

// Starts a scan: decimates and FFTs the live mic signal for `seconds`,
// averaging the magnitude spectrum across every block processed, then
// keeps up to `n_max` bins whose averaged magnitude exceeds `x_thresh`,
// sorted by descending magnitude. Restarts (discarding) any scan already
// in progress.
void pdm_mic_fft_scan_start(uint32_t seconds, uint32_t n_max, uint32_t x_thresh);

// Returns true once the scan is complete and its results are ready to
// read; while still running, *elapsed_ms/*total_ms report progress.
bool pdm_mic_fft_scan_ready(uint32_t *elapsed_ms, uint32_t *total_ms);

// Valid only once pdm_mic_fft_scan_ready() returns true.
uint32_t pdm_mic_fft_scan_result_count(void);
uint32_t pdm_mic_fft_scan_result_freq_hz(uint32_t i);
uint32_t pdm_mic_fft_scan_result_mag(uint32_t i);

// Called by pdm_mic.c's pdm_process_buffer() with each freshly captured
// raw byte buffer; a no-op whenever no scan is active.
void pdm_fft_scan_feed(const uint8_t *buf, int n_bytes);

#endif
