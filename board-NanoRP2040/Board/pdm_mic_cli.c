// pdm_mic_cli.c — CLI word exercising pdm_mic.c (see its file header for
// pin assignments, clock rate, and what the popcount-spread metric means).
//
// Mirrors mstats/0stats: each call prints the window since the last call,
// then resets it, so running it repeatedly gives a live feel for whether
// the spread widens when you talk.

#include "printers.h"
#include "pdm_mic.h"
#include "pdm_mic_cli.h"
#include "pdm_fft_scan.h"
#include "pdm_dtmf.h"
#include "cli.h"

void mic_level_cli(void) {
    pdm_mic_init();

    uint32_t min_pc, max_pc, words;
    pdm_mic_read_window(&min_pc, &max_pc, &words);

    if (words == 0) {
        print("mic: no words captured yet (call again shortly)");
        printCr();
        return;
    }

    print("mic: words="); printDec(words);
    print(" min="); printDec(min_pc);
    print(" max="); printDec(max_pc);
    print(" spread="); printDec(max_pc - min_pc);
    printCr();
}

void mic_dma_stats_cli(void) {
    pdm_mic_init();
    uint32_t h[5];
    pdm_mic_read_isr_fifo_hist(h);
    print("mic-dma: FIFO level at ISR entry 0/1/2/3/4+ = ");
    for (int i = 0; i < 5; i++) { printDec(h[i]); print(i < 4 ? " / " : ""); }
    printCr();
    uint32_t p[5];
    uint32_t st[3];
    pdm_mic_read_stage_us(st);
    pdm_mic_read_proc_stats(p);
    print("mic-dma: buffers="); printDec(p[0]);
    print(" dropped="); printDec(p[1]);
    print(" processed="); printDec(p[2]);
    print(" proc_max_us="); printDec(p[3]);
    print(" proc_avg_us="); printDec(p[2] ? p[4] / p[2] : 0);
    print(" per-buf us: fft="); printDec(p[2] ? st[0] / p[2] : 0);
    print(" dtmf="); printDec(p[2] ? st[1] / p[2] : 0);
    print(" voice="); printDec(p[2] ? st[2] / p[2] : 0);
    printCr();
}

void mic_scope_mirror_cli(void) {
    pdm_mic_start_scope_mirror();
    print("mic: scope mirror running -- probe D8 (clock) and D9 (data)");
    printCr();
}

void mic_average_cli(void) {
    pdm_mic_init();
    uint32_t avg_x1000, words;
    pdm_mic_read_average(&avg_x1000, &words);
    print("mic-average: words="); printDec(words);
    print(" avg_popcount_x1000="); printDec(avg_x1000);
    printCr();
}

void mic_rawminmax_cli(void) {
    pdm_mic_init();
    uint32_t mn, mx;
    pdm_mic_read_raw_minmax(&mn, &mx);
    print("mic-rawminmax: min="); printDec(mn);
    print(" max="); printDec(mx);
    print(" spread="); printDec(mx - mn);
    printCr();
}

void mic_fft_start_cli(void) {
    pdm_mic_fft_start();
    print("mic: fft capture started -- call mic-fft-dump shortly");
    printCr();
}

void mic_fft_dump_cli(void) {
    uint32_t count;
    bool ready = pdm_mic_fft_ready(&count);
    if (!ready) {
        print("mic: still capturing, only "); printDec(count); print(" words so far -- try again");
        printCr();
        return;
    }
    print("mic-fft-dump: "); printDec(count); print(" words follow");
    printCr();
    for (uint32_t i = 0; i < count; i++) {
        printHex(pdm_mic_fft_word(i));
        printCr();
    }
    print("mic-fft-dump: done");
    printCr();
}

// ( s n x ) -- capture live for s seconds, then report up to n frequency
// peaks (within the ~8kHz audio band -- see pdm_fft_scan.c) whose averaged
// magnitude exceeds x. Non-blocking: starts the scan and returns
// immediately; poll mic-fft-scan-dump for the result. "magnitude" is a new
// on-device metric, not the same units as mic-fft-dump's host-side FFT, so
// x needs its own empirical calibration -- start at 0 to see everything,
// then raise it toward whatever a real tone reports to filter out the
// quiet-room floor (observed this session: ~600-900 while quiet, ~15000-
// 40000 with a loud, close tone).
void mic_fft_scan_cli(void) {
    uint32_t x = (uint32_t)ret();
    uint32_t n = (uint32_t)ret();
    uint32_t s = (uint32_t)ret();
    if (s < 1 || n < 1) {
        print("mic-fft-scan: ( s n x ) with s >= 1 seconds, n >= 1 peaks");
        printCr();
        return;
    }
    pdm_mic_init();
    pdm_mic_fft_scan_start(s, n, x);
    print("mic-fft-scan: running for "); printDec(s);
    print("s -- call mic-fft-scan-dump when done");
    printCr();
}

// Polls the scan started by mic-fft-scan; prints progress while still
// running, or the result as CSV (freq_hz,magnitude) once done.
void mic_fft_scan_dump_cli(void) {
    uint32_t elapsed_ms, total_ms;
    bool ready = pdm_mic_fft_scan_ready(&elapsed_ms, &total_ms);
    if (!ready) {
        print("mic-fft-scan-dump: still running, "); printDec(elapsed_ms);
        print("ms of "); printDec(total_ms); print("ms -- try again");
        printCr();
        return;
    }
    uint32_t count = pdm_mic_fft_scan_result_count();
    print("freq_hz,magnitude");
    printCr();
    for (uint32_t i = 0; i < count; i++) {
        printDec(pdm_mic_fft_scan_result_freq_hz(i));
        print(",");
        printDec(pdm_mic_fft_scan_result_mag(i));
        printCr();
    }
}

// Drains whatever confirmed DTMF digits (see pdm_dtmf.c) have been
// pressed since the last call -- the decoder itself always runs in the
// background, this just reads its queue.
void dtmf_read_cli(void) {
    pdm_mic_init(); // ensure the capture pipeline this decoder feeds off is running
    char digits[DTMF_QUEUE_CAP];
    uint32_t count;
    pdm_dtmf_read(digits, DTMF_QUEUE_CAP, &count);
    if (count == 0) {
        print("dtmf-read: none");
        printCr();
        return;
    }
    print("dtmf-read: ");
    for (uint32_t i = 0; i < count; i++) printChar((unsigned char)digits[i]);
    printCr();
}

// Drains and prints (digit, hold-duration-ms) for presses whose run has
// fully ended since the last call -- a diagnostic for how long each
// keypress was actually held (e.g. to check whether a dropped digit was
// held shorter than the decoder's confirm window).
void dtmf_durations_cli(void) {
    pdm_mic_init(); // ensure the capture pipeline this decoder feeds off is running
    char digits[DTMF_QUEUE_CAP];
    uint32_t durations[DTMF_QUEUE_CAP];
    uint32_t count;
    pdm_dtmf_read_durations(digits, durations, DTMF_QUEUE_CAP, &count);
    if (count == 0) {
        print("dtmf-durations: none");
        printCr();
        return;
    }
    print("dtmf-durations: ");
    for (uint32_t i = 0; i < count; i++) {
        printChar((unsigned char)digits[i]);
        print("=");
        printDec(durations[i]);
        print("ms ");
    }
    printCr();
}

// ( s ) -- measures each of the 8 filters' own quiet-room baseline over s
// seconds (run this somewhere quiet first). Non-blocking: starts and
// returns immediately; check progress/completion via dtmf-level.
void dtmf_calibrate_cli(void) {
    pdm_mic_init(); // ensure the capture pipeline this decoder feeds off is running
    uint32_t s = (uint32_t)ret();
    if (s < 1) {
        print("dtmf-calibrate: ( s ) with s >= 1 seconds -- run somewhere quiet");
        printCr();
        return;
    }
    pdm_dtmf_calibrate_start(s);
    print("dtmf-calibrate: measuring quiet-room baseline for "); printDec(s);
    print("s -- check dtmf-level for progress");
    printCr();
}

// Live snapshot of the 8 Goertzel magnitudes, normalized against each
// filter's own calibrated baseline (1000 == exactly at baseline), for
// calibrating DTMF_NORM_ABS_THRESH/DTMF_DISCRIM_RATIO_* (see pdm_dtmf.c)
// against a real DTMF source. Not debounced -- just what that one block
// alone would decode, if anything. Reports calibration progress instead
// while dtmf-calibrate is still running.
void dtmf_level_cli(void) {
    pdm_mic_init(); // ensure the capture pipeline this decoder feeds off is running
    uint32_t elapsed_ms, total_ms;
    if (pdm_dtmf_calibrating(&elapsed_ms, &total_ms)) {
        print("dtmf-level: calibrating, "); printDec(elapsed_ms);
        print("ms of "); printDec(total_ms); print("ms");
        printCr();
        return;
    }
    uint32_t norm[8];
    char candidate;
    pdm_dtmf_level(norm, &candidate);
    print("dtmf-level: row(697,770,852,941)=");
    for (int i = 0; i < 4; i++) { printDec(norm[i]); print(" "); }
    print(" col(1209,1336,1477,1633)=");
    for (int i = 4; i < 8; i++) { printDec(norm[i]); print(" "); }
    print(" candidate=");
    if (candidate) printChar((unsigned char)candidate); else print("none");
    printCr();
}
