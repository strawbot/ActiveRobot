// postmortem.c — see postmortem.h

#include "postmortem.h"
#include "tea.h"
#include "printers.h"

#define PM_MAGIC   0x504D0001u   // "PM", record version 1
#define PM_FAILED  0xFA11ED01u

enum {                       // word index in the board's reset-surviving store
    W_MAGIC,
    W_ISR_MS,                // getTime() at the last interrupt-level beat
    W_MAIN_BEATS,            // main-loop counter as of that beat
    W_MAIN_MS,               // getTime() when that counter was last seen to change
    W_FAILED,                // PM_FAILED if system_failure() ran
    W_REASON,
    W_CALLER,                // return address into the BLACK_HOLE() site
    W_IPSR,
    W_ACTION,                // action that was running
    W_FAIL_MS,
};

static const postmortem_hw_t *hw;
static volatile uint32_t main_beats;
static uint32_t seen_beats, changed_ms;

static uint32_t prev[POSTMORTEM_WORDS];   // the previous run's record, taken at init
static uint32_t prev_flags;
static bool     have_prev;

void postmortem_bind_hw(const postmortem_hw_t *ops) { hw = ops; }

// Thread-level beat: an after() action, so it only advances while the main loop
// is dispatching queued actions. (A pass counter in the run loop would not do: on
// the Nano run() does not return while actions keep arriving.)
static void thread_beat(void) {
    main_beats++;
    after(secs(1), thread_beat);
}

void postmortem_isr_beat(void) {
    if (!hw) return;
    uint32_t now_ms = (uint32_t)getTime(), beats = main_beats;
    if (beats != seen_beats) { seen_beats = beats; changed_ms = now_ms; }
    hw->store(W_ISR_MS, now_ms);
    hw->store(W_MAIN_BEATS, beats);
    hw->store(W_MAIN_MS, changed_ms);
}

void postmortem_failure(Long reason, uint32_t caller, uint32_t ipsr) {
    if (!hw) return;
    hw->store(W_REASON, (uint32_t)reason);
    hw->store(W_CALLER, caller);
    hw->store(W_IPSR, ipsr);
    hw->store(W_ACTION, (uint32_t)(uintptr_t)action_running());
    hw->store(W_FAIL_MS, (uint32_t)getTime());
    hw->store(W_FAILED, PM_FAILED);   // last: a half-written failure is not reported
}

void postmortem_init(void) {
    namedAction(thread_beat);
    if (!hw) return;
    have_prev = hw->load(W_MAGIC) == PM_MAGIC;
    if (have_prev)
        for (unsigned i = 0; i < POSTMORTEM_WORDS; i++) prev[i] = hw->load(i);
    prev_flags = hw->reset_flags ? hw->reset_flags() : 0;

    changed_ms = (uint32_t)getTime();
    for (unsigned i = 0; i < POSTMORTEM_WORDS; i++) hw->store(i, 0);
    hw->store(W_MAGIC, PM_MAGIC);
    postmortem_isr_beat();
    after(secs(1), thread_beat);
}

static void pm_ms(const char *label, uint32_t ms) {
    print(label), printDec0(ms / 1000), print("."), printDec0(ms % 1000 / 100), print(" s into the run\n");
}

void show_postmortem(void) {
    if (!hw) { print("postmortem: no storage bound\n"); return; }
    print("reset flags 0x"), printHex(prev_flags), printCr();
    if (!have_prev) { print("no previous record (first boot, or the backup storage lost power)\n"); return; }

    pm_ms("last interrupt beat ", prev[W_ISR_MS]);
    pm_ms("main loop last moved ", prev[W_MAIN_MS]);
    print("main loop beats "), printDec(prev[W_MAIN_BEATS]), printCr();
    if (prev[W_FAILED] != PM_FAILED) {
        print("no system_failure() recorded\n");
        return;
    }
    print("system_failure reason "), printDec(prev[W_REASON]);
    print("  caller 0x"), printHex(prev[W_CALLER]);
    print("  ipsr "), printDec(prev[W_IPSR]);
    print("  action 0x"), printHex(prev[W_ACTION]), printCr();
    pm_ms("failed ", prev[W_FAIL_MS]);
}
