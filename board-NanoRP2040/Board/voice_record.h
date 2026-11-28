// voice_record.h -- captures labeled voice-command clips through the real
// onboard mic, for retraining train_and_export_voice.py against this
// mic's actual characteristics instead of (or alongside) synthetic
// TTS/Speech-Commands audio. See voice_record.c for the auto-segmentation
// design (energy-baseline VAD, not fixed time windows -- found on real
// hardware that tones were tripping the live CNN; the same idea applies
// here: listen for "jumps X dB above the measured quiet background", not
// a blind timer).

#ifndef BOARD_VOICE_RECORD_H_
#define BOARD_VOICE_RECORD_H_

#include <stdint.h>
#include <stdbool.h>

// Starts a labeled-recording session covering `cycles` repeats of the
// fixed word sequence (voice_record.c's WORDS -- must match
// train_and_export_voice.py's TARGET_WORDS exactly, same order). Call it,
// then stay quiet for ~1s while it measures the background noise level;
// it prints when it's ready, then speak the 9 words in order with a
// short pause between each -- it auto-segments on energy, no per-word
// command needed. A long pause ends the session (or after `cycles`
// repeats complete). Each captured word is written to Robot/storage/fs
// as its own file (rec_<word>_<NN>), pull them off with hexdump/the web
// file browser. Non-blocking; a no-op (prints why) if a session is
// already running.
void voice_record_start(uint32_t cycles);

// True while a session (calibrating or capturing) is in progress --
// voice_cmd.c checks this to suspend normal CNN recognition/auto-print
// while recording (so the two don't interleave confusingly), and to know
// whether to forward samples via voice_record_feed_sample below.
bool voice_record_active(void);

// Called by voice_cmd.c with every decimated 8kHz PCM sample, in
// parallel with its own normal frontend feed, only while
// voice_record_active() -- a no-op otherwise, so this costs nothing
// outside an active session.
void voice_record_feed_sample(int16_t sample);

#endif // BOARD_VOICE_RECORD_H_
