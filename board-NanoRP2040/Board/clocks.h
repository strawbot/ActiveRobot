#ifndef BOARD_CLOCKS_H_
#define BOARD_CLOCKS_H_

#include "ttypes.h"

// Board-specific additions to TimbreOS/clocks.h's Clock API: a software UTC
// clock seeded from build_timestamp[] at boot (see Board/clocks.c — no
// battery-backed hardware RTC is wired up this pass).
void set_utc(Long utc);
Long tick_get_utc(void);

void blink_identify(Long seconds);   // flash the LED fast for a while instead of the heartbeat

// True if this boot was caused by the watchdog (Board/clocks.c's
// pat_dog()/watchdog_enable()) firing, rather than a power cycle or a
// manual/update/reboot reset. Latched once at boot — see its own comment in
// clocks.c for why it can't just be read live from hardware/watchdog.h.
bool watchdog_caused_last_reset(void);

#endif
