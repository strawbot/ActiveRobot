// pdm_melspec_cli.c — CLI words exercising pdm_melspec.c. Mirrors
// pdm_mic_cli.c's dtmf-calibrate/dtmf-level pair.

#include "printers.h"
#include "pdm_mic.h"
#include "pdm_melspec.h"
#include "pdm_melspec_cli.h"
#include "cli.h"

void melspec_calibrate_cli(void) {
    pdm_mic_init(); // ensure the capture pipeline this feeds off is running
    uint32_t s = (uint32_t)ret();
    if (s < 1) {
        print("melspec-calibrate: ( s ) with s >= 1 seconds -- run somewhere quiet");
        printCr();
        return;
    }
    pdm_melspec_calibrate_start(s);
    print("melspec-calibrate: measuring quiet-room baseline for "); printDec(s);
    print("s -- check melspec-level for progress");
    printCr();
}

// Live snapshot of the VAD energy gate (1000 == exactly at the calibrated
// quiet-room baseline), for tuning MELSPEC_ACTIVE_RATIO against real noise.
void melspec_level_cli(void) {
    pdm_mic_init();
    uint32_t elapsed_ms, total_ms;
    if (pdm_melspec_calibrating(&elapsed_ms, &total_ms)) {
        print("melspec-level: calibrating, "); printDec(elapsed_ms);
        print("ms of "); printDec(total_ms); print("ms");
        printCr();
        return;
    }
    uint32_t energy_norm;
    bool active;
    pdm_melspec_level(&energy_norm, &active);
    print("melspec-level: energy="); printDec(energy_norm);
    print(active ? " ACTIVE" : " quiet");
    printCr();
}

// Dumps the most recent frame's mel-band energies, if one was judged
// active since the last call (see pdm_melspec_read). A no-op, harmless to
// call repeatedly, when nothing new has landed.
void melspec_dump_cli(void) {
    pdm_mic_init();
    uint32_t bands[MELSPEC_NUM_MEL];
    if (!pdm_melspec_read(bands)) {
        print("melspec-dump: no new active frame since last call");
        printCr();
        return;
    }
    print("melspec-dump:");
    for (int i = 0; i < MELSPEC_NUM_MEL; i++) {
        print(" "); printDec(bands[i]);
    }
    printCr();
}
