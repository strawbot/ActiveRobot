// clocks.c — Arduino Nano RP2040 Connect board-specific clock code.
//
// TimbreOS/clocks.c provides the board-agnostic utilities:
//   timestamp_to_utc, epoch_to_tm, tm_to_epoch, over_due, micro_sleep,
//   print_build_banner, show_timer.
//
// CLOCK_HAS_BLINK, CLOCK_HAS_INIT, CLOCK_HAS_TICKS, CLOCK_HAS_DELTA are
// defined in project_defs.h, so this file owns all hardware clock functions.
//
// ── CLOCK ARCHITECTURE ──────────────────────────────────────────────────────
//
// XOSC/PLL/clk_sys/clk_usb/clk_peri bring-up already happened before main()
// runs at all: crt0.S calls pico-sdk's own runtime_init() (see pico-sdk/
// rp2_common/pico_runtime_init/runtime_init_clocks.c), which is the same,
// fully-tested bring-up pico-sdk itself relies on — there was no reason to
// hand-roll RP2040's XOSC/PLL register sequence when the vendored SDK
// already gets it right. init_clocks() below only arms what TimbreOS itself
// needs on top of that: the scheduler's one-shot delta alarm, and the
// heartbeat LED's first schedule.
//
//   TIMER (hardware_timer) — a single free-running 64-bit microsecond
//                 counter (we use the low 32 bits, TIMERAWL) feeds both
//                 get_ticks() and sysTicks(); see project_defs.h for why
//                 there's no separate cycle counter on Cortex-M0+.
//   ALARM0/TIMER_IRQ_0 — one-shot delta alarm for set_delta_alarm()/
//                 delta_alarm(), the scheduler's own wake-up mechanism.
//
// No hardware RTC is wired up this pass: the RP2040 does have an on-chip AON
// RTC peripheral (hardware_rtc), but it needs its own clock-tree feed and is
// not battery-backed on this board without external wiring, so it would not
// actually survive a power cycle any better than the software clock below.
// tick_get_utc() is therefore a software seconds-since-build clock, seeded
// from build_timestamp[] at boot: correct immediately after a fresh flash,
// but it resets to the build time (not wall-clock time) on every reboot.
// Wiring hardware_rtc (or an external RTC/NTP source) is a clean follow-up.

#include "tea.h"
#include "printers.h"
#include "cli.h"
#include "clocks.h"
#include "project_defs.h"
#include "board_id.h"

#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/structs/timer.h"
#include "hardware/watchdog.h"
#include "pico/platform.h"

extern const char build_timestamp[];

#define LED_PIN PICO_DEFAULT_LED_PIN   // GPIO6 — see pico-sdk boards/arduino_nano_rp2040_connect.h

// ── Software UTC clock (see file header) ────────────────────────────────────

static Long utc_base_ticks;   // get_ticks() value at the moment utc_base was set
static Long utc_base;

void set_utc(Long utc) {
    utc_base = utc;
    utc_base_ticks = get_ticks();
}

Long tick_get_utc(void) {
    return utc_base + (Long)(((Long)get_ticks() - utc_base_ticks) / ONE_SECOND);
}

// ── Uptime / sysTicks source ────────────────────────────────────────────────

Long get_ticks(void) {
    return (Long)timer_hw->timerawl;
}

// ── Delta alarm (one-shot, TIMER ALARM0 / TIMER_IRQ_0) ──────────────────────

static void delta_alarm_isr(void) {
    timer_hw->intr = 1u << 0;   // write-1-to-clear ALARM0's pending bit
    delta_alarm();
}

void set_delta_alarm(Long t) {
    if (t < 1) t = 1;
    // Absolute compare, not a reload-from-zero: ALARM0 fires when TIMERAWL
    // reaches this value, so arming it is just "now + t" in the same 1 MHz
    // units get_ticks() uses.
    timer_hw->alarm[0] = timer_hw->timerawl + (uint32_t)t;
}

void delta_alarm(void) { now(*alarmEvent); }

// ── Watchdog ─────────────────────────────────────────────────────────────────
//
// blink_leds() later(pat_dog)s itself on every call (see below): since
// blink_leds() is dispatched via in() — true interrupt-level, independent
// of whether the main loop is making progress — a pat only actually reaches
// watchdog_update() if run() is still alive and draining the action queue.
// So this catches all three failure modes at once: the TIMER tick/ALARM0
// IRQ stopping (blink_leds() itself never fires), interrupts getting
// globally blocked (same), or the main loop hanging on something that
// isn't an IRQ at all (blink_leds() keeps firing and queuing pats, but
// run() never gets back around to running one) — any of those means
// watchdog_update() stops happening and the chip resets itself instead of
// needing a physical power-cycle.
//
// 3000ms is the longest gap blink_leds() goes between its own calls
// (SPACE2 below, 798ms) times roughly 3-4x headroom, so ordinary scheduling
// jitter never trips it.
#define WATCHDOG_TIMEOUT_MS 3000

static void pat_dog(void) { watchdog_update(); }

// watchdog_enable_caused_reboot() reflects the scratch-register marker
// *as of whenever it's called* - and init_clocks() below calls
// watchdog_enable() itself on every boot, which immediately (re)writes
// that same marker regardless of what actually caused this boot. So the
// real cause has to be read and latched before our own watchdog_enable()
// call overwrites it, not read live later from show_sys().
static bool watchdog_was_cause;

bool watchdog_caused_last_reset(void) { return watchdog_was_cause; }

// ── LED heartbeat ────────────────────────────────────────────────────────────
//
// Double-blink: short-on - gap - short-on - long-gap, once a second. Same
// shape as every other board's heartbeat (see board-NanoR4/Board/clocks.c)
// — a liveness signal whose own timeliness is the thing being reported, so
// it runs via in() (true interrupt-level dispatch) rather than after()/the
// cooperative queue; see that file's comment for why that distinction
// matters here.

#define ON_TIME 2

// `whoami` (board_id.c) asks for a fast flash in place of the heartbeat for
// a few seconds, so one of several identical boards can be picked out by
// eye. blink_leds() stays the only code that touches the LED; it counts
// these 100 ms steps down. Same scheme as board-NanoR4's clocks.c.
#define IDENTIFY_STEP_MS 100
static volatile Long identify_steps;

void blink_identify(Long seconds) {
    identify_steps = seconds * (1000 / IDENTIFY_STEP_MS);   // even, so the last step is "off"
}

// Same fast-flash shape as identify, but its own state: pdm_dtmf.c calls
// this every time it confirms a new digit, which both starts the blink
// on the first tone of a sequence (a clear, observable "I'm receiving
// you" signal, since the DTMF decoder itself runs continuously in the
// background with no other start/stop) and extends it on every
// subsequent digit; left untouched, it counts down and blink_leds()
// falls back to the normal heartbeat once 5s (the caller's choice, not
// fixed here) pass with no new digit. Kept separate from identify_steps
// -- conflating "actively decoding a touch-tone sequence" with "flash so
// this board can be told apart from others by eye" would make whoami and
// live DTMF decoding fight over the same countdown.
#define DTMF_LISTEN_STEP_MS 100
static volatile Long dtmf_listen_steps;

void blink_dtmf_listening(Long seconds) {
    dtmf_listen_steps = seconds * (1000 / DTMF_LISTEN_STEP_MS);
}

// A third, slower state: pdm_dtmf.c calls this once a dtmf-calibrate run
// finishes, as a plain "the board just measured its baseline and is
// trustworthy to use now" signal -- a single, clearly-paced blink,
// visually distinct from both dtmf_listen_steps' rapid flash and the
// normal double-blink heartbeat, so a human watching the LED (not the
// serial console) can tell boot/calibrating apart from ready apart from
// actively receiving a sequence. Same priority scheme as the other two:
// checked after identify and dtmf_listen, before falling through to the
// heartbeat, and it's the caller's job to decide how long it should show
// (a few seconds is enough to be seen once without lingering forever).
#define READY_STEP_MS 400
static volatile Long ready_steps;

void blink_ready(Long seconds) {
    ready_steps = seconds * (1000 / READY_STEP_MS);
}

// A fourth state, voice_cmd.c's own, at 200ms/step -- between
// dtmf_listen_steps' 100ms flutter and ready_steps' 400ms blink, kept
// independent of both for the same reason they're independent of each
// other: a recognized voice command and a confirmed DTMF digit shouldn't
// fight over, extend, or cut short each other's indicator.
#define VOICE_HEARD_STEP_MS 200
static volatile Long voice_heard_steps;

void blink_voice_heard(Long seconds) {
    voice_heard_steps = seconds * (1000 / VOICE_HEARD_STEP_MS);
}

void blink_leds(void) {
    Long t;
    later(pat_dog);
    if (identify_steps) {
        gpio_put(LED_PIN, (--identify_steps & 1) ? 1 : 0);
        in(msec(IDENTIFY_STEP_MS), blink_leds);
        return;
    }
    if (dtmf_listen_steps) {
        gpio_put(LED_PIN, (--dtmf_listen_steps & 1) ? 1 : 0);
        in(msec(DTMF_LISTEN_STEP_MS), blink_leds);
        return;
    }
    if (voice_heard_steps) {
        gpio_put(LED_PIN, (--voice_heard_steps & 1) ? 1 : 0);
        in(msec(VOICE_HEARD_STEP_MS), blink_leds);
        return;
    }
    if (ready_steps) {
        gpio_put(LED_PIN, (--ready_steps & 1) ? 1 : 0);
        in(msec(READY_STEP_MS), blink_leds);
        return;
    }
    static enum { GREEN1, SPACE1, GREEN2, SPACE2 } phase = SPACE2;
    switch (phase) {
    case GREEN1: gpio_put(LED_PIN, 1); phase = SPACE1; t = ON_TIME;       break;
    case SPACE1: gpio_put(LED_PIN, 0); phase = GREEN2; t = 200 - ON_TIME; break;
    case GREEN2: gpio_put(LED_PIN, 1); phase = SPACE2; t = ON_TIME;       break;
    default:
    case SPACE2: gpio_put(LED_PIN, 0); phase = GREEN1; t = 800 - ON_TIME; break;
    }
    in(msec(t), blink_leds);
}

// ── init_clocks ───────────────────────────────────────────────────────────

void init_clocks(void) {
    never(alarmEvent);

    // Must happen before watchdog_enable() below, which overwrites the
    // very marker this reads - see watchdog_was_cause's own comment.
    watchdog_was_cause = watchdog_enable_caused_reboot();

    // board_serial() (board_id.c) must be called for the first time here,
    // before any interrupt is enabled below: it briefly takes flash out of
    // XIP mode to read the RUID, which an ISR executing from flash during
    // that window would fault on. This caches the result, so later callers
    // (the USB string-descriptor callback, well after interrupts are on)
    // never retouch flash.
    board_serial();

    gpio_init(LED_PIN);
    gpio_set_dir(LED_PIN, true);

    irq_set_exclusive_handler(TIMER_IRQ_0, delta_alarm_isr);
    irq_set_enabled(TIMER_IRQ_0, true);
    hw_set_bits(&timer_hw->inte, 1u << 0);

    later(blink_leds);
    namedAction(blink_leds);
    namedAction(pat_dog);

    set_utc(timestamp_to_utc(build_timestamp));

    // Armed last, once the scheduler/heartbeat are already queued to run:
    // pause_on_debug=true so a debugger stepping through code doesn't get
    // reset out from under itself.
    watchdog_enable(WATCHDOG_TIMEOUT_MS, true);
}
