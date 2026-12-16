// voice_cmd.h -- continuous on-device voice-command recognition over the
// raw PDM bitstream pdm_mic.c captures. See voice_cmd.c's file header for
// the full pipeline (CIC decimate to 8kHz -> voice_frontend.c's FFT/mel
// frontend on Core0 -> voice_infer.c's DS-CNN on Core1).
//
// Supersedes pdm_melspec.c for this purpose: that module did the same
// FFT/mel stage (same FFT size, same mel bin count) but at 16kHz and
// without a trained model behind it -- its own header said as much ("the
// CNN itself ... is out of scope here"). Now that voice_frontend.c +
// voice_infer.c + a real trained voice_model_weights.h exist, matched to
// an 8kHz pipeline, running both would mean two near-identical FFT/mel
// computations per frame for no benefit -- so pdm_melspec.c (and its
// melspec-* CLI words) were removed rather than kept alongside this.

#ifndef BOARD_VOICE_CMD_H_
#define BOARD_VOICE_CMD_H_

#include <stdint.h>
#include <stdbool.h>
#include "voice_infer.h" // voice_cmd_t

// Call once, before the first voice_cmd_feed() -- idempotent.
void voice_cmd_init(void);

// Called by pdm_mic.c's pdm_process_buffer() with each freshly captured
// raw PDM byte buffer, alongside pdm_dtmf_feed's identical sibling hook.
// Always active once pdm_mic_init() has run. Decimates to 8kHz PCM, feeds
// voice_frontend.c's frontend, and dispatches a Core1 inference whenever a
// full speech window is ready. Prints the result via printers.h as soon
// as Core1 finishes (this runs on Core0, which owns all CLI/print output;
// Core1 only ever writes the shared result fields voice_cmd_last() reads).
void voice_cmd_feed(const uint8_t *buf, int n_bytes);

// Last recognized command and its confidence margin (top logit minus runner-up, INT8 output units), regardless of whether
// it has already been auto-printed. VOICE_CMD_SILENCE / score 0 before
// anything has ever been recognized.
void voice_cmd_last(voice_cmd_t *out_cmd, int32_t *out_score);

// Smallest winning margin (see voice_cmd_last) that counts as "heard"; anything
// narrower is printed as "voice: unsure" and ignored. 0 disables the filter.
void voice_cmd_set_min_margin(int32_t margin);

// Wake name: commands (other than STOP) are accepted only for this many seconds after the robot
// hears its name (VOICE_CMD_MARVIN), each accepted command restarting the timer. 0 = no name needed.
void voice_cmd_set_arm_seconds(uint32_t seconds);
uint32_t voice_cmd_get_arm_seconds(void);

// Window gate (see GATE_* in src/voice_frontend.h): on by default. Windows that do not look like a spoken word
// are dropped before the CNN. Stats count windows handed on / dropped since boot.
void voice_cmd_set_gate(bool on);
void voice_cmd_gate_stats(uint32_t *passed, uint32_t *gated);

// Deaf mode (voice-listen CLI word): while off, results are not reported at all.
void voice_cmd_set_listening(bool on);
bool voice_cmd_get_listening(void);
int32_t voice_cmd_get_min_margin(void);

// On/off switch for voice_cmd_feed's automatic "voice: heard ..." print
// when the recognized command is SILENCE -- on by default. Ambient noise
// periodically classified (correctly) as silence can otherwise spam the
// console over a long session; non-silence results always print
// regardless of this setting.
void voice_cmd_set_report_silence(bool on);

#endif // BOARD_VOICE_CMD_H_
