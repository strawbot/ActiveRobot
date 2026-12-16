// voice_cmd_cli.c -- CLI words exercising voice_cmd.c. Mirrors
// pdm_melspec_cli.c's pdm_mic_init()-first, print-current-state style.

#include "printers.h"
#include "cli.h"
#include "pdm_mic.h"
#include "voice_cmd.h"
#include "voice_record.h"
#include "voice_cmd_cli.h"

// Last recognized command and its raw argmax score, on demand -- the same
// result voice_cmd_feed() auto-prints as soon as it lands, just readable
// again later without needing to catch that one print.
void voice_last_cli(void) {
    pdm_mic_init(); // ensure the capture pipeline this feeds off is running
    voice_cmd_t cmd;
    int32_t score;
    voice_cmd_last(&cmd, &score);
    print("voice-last: \""); print(VOICE_CMD_NAMES[cmd]);
    print("\" score="); printDec((uint32_t)(score < 0 ? -score : score));
    printCr();
}

// Starts a labeled-recording session for retraining against this board's
// real mic -- see voice_record.h for the full flow (stay quiet for ~1s
// while it measures background noise, then speak the 9 target words in
// order, repeated `cycles` times).
void voice_record_cli(void) {
    pdm_mic_init(); // ensure the capture pipeline this feeds off is running
    uint32_t cycles = (uint32_t)ret();
    if (cycles < 1) {
        print("voice-record: ( cycles ) with cycles >= 1 -- repeats of the 9-word sequence");
        printCr();
        return;
    }
    voice_record_start(cycles);
}

// (0|1) on/off switch for auto-printing "voice: heard "SILENCE"..." every
// time ambient noise crosses the VAD threshold and gets classified as
// silence -- see voice_cmd_set_report_silence's header comment.
// (n) confidence cutoff: answers whose winning margin is below n are "unsure"
// and ignored. 0 = off.
void voice_min_margin_cli(void) {
    int32_t n = (int32_t)ret();
    if (n < 0) n = 0;
    voice_cmd_set_min_margin(n);
    print("voice-min-margin: "); printDec((uint32_t)n);
    printCr();
}

// (0|1) listening on/off: 0 = deaf -- recognition results are dropped (no print,
// no blink) until switched back on. For talking in the room without commands.
void voice_listen_cli(void) {
    uint32_t on = (uint32_t)ret();
    voice_cmd_set_listening(on != 0);
    print("voice-listen: "); print(on != 0 ? "on" : "off");
    printCr();
}

// (0|1) window gate on/off, then prints "passed N gated M": windows handed to the model / dropped as not word-shaped.
void voice_gate_cli(void) {
    uint32_t on = (uint32_t)ret();
    voice_cmd_set_gate(on != 0);
    uint32_t passed, gated;
    voice_cmd_gate_stats(&passed, &gated);
    print("voice-gate: "); print(on != 0 ? "on" : "off");
    print("  passed "); printDec(passed); print("  gated "); printDec(gated);
    printCr();
}

// (seconds) wake-name timeout: commands other than STOP are accepted for this long after the name was heard
// (each accepted command restarts it); 0 = no name needed. Default 8.
void voice_arm_cli(void) {
    uint32_t s = (uint32_t)ret();
    voice_cmd_set_arm_seconds(s);
    print("voice-arm: "); if (s) { printDec(s); print(" s after the name"); } else print("off (always armed)");
    printCr();
}

void voice_report_silence_cli(void) {
    uint32_t on = (uint32_t)ret();
    voice_cmd_set_report_silence(on != 0);
    print("voice-report-silence: "); print(on != 0 ? "on" : "off");
    printCr();
}
