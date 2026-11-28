#ifndef BOARD_CLOCKS_H_
#define BOARD_CLOCKS_H_

#include "ttypes.h"

// Board-specific additions to TimbreOS/clocks.h's Clock API: a software UTC
// clock seeded from build_timestamp[] at boot (see Board/clocks.c — no
// battery-backed hardware RTC is wired up this pass).
void set_utc(Long utc);
Long tick_get_utc(void);

void blink_identify(Long seconds);   // flash the LED fast for a while instead of the heartbeat

// Same fast-flash shape as blink_identify, but its own independent
// countdown -- pdm_dtmf.c calls this on every newly confirmed digit, to
// (re)start/extend a "receiving a touch-tone sequence" indicator without
// fighting whoami's identify countdown for the same state.
void blink_dtmf_listening(Long seconds);

// A single, clearly-paced blink (400ms/step, slower than
// blink_dtmf_listening's rapid flash) -- pdm_dtmf.c calls this once a
// dtmf-calibrate run finishes, as a "the board just measured its
// baseline and is ready to use" signal distinct from both the rapid
// flash and the normal heartbeat.
void blink_ready(Long seconds);

// A third independent countdown, 200ms/step -- deliberately between
// blink_dtmf_listening's 100ms flutter and blink_ready's 400ms blink, so
// a human watching the single LED can tell "DTMF digit confirmed" apart
// from "voice command recognized" apart from "ready" by eye. voice_cmd.c
// calls this on every non-SILENCE recognition, not on every classified
// window (SILENCE is the common case and would make the LED blink almost
// continuously, defeating the point).
void blink_voice_heard(Long seconds);

// True if this boot was caused by the watchdog (Board/clocks.c's
// pat_dog()/watchdog_enable()) firing, rather than a power cycle or a
// manual/update/reboot reset. Latched once at boot — see its own comment in
// clocks.c for why it can't just be read live from hardware/watchdog.h.
bool watchdog_caused_last_reset(void);

#endif
