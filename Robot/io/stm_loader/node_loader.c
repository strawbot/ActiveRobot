// Robot/io/stm_loader/node_loader.c — see node_loader.h. Cooperative: one transmission per action,
// the waits between them are after() timers, nothing blocks.

#include "node_loader.h"

#include <stdbool.h>
#include <stdint.h>

#include "tea.h"
#include "cli.h"
#include "printers.h"
#include "clocks.h"
#include "stm_loader.h"
#include "ramload_host.h"

static const node_loader_hw_t *g_hw;
static const node_loader_image_t *g_img;

void node_loader_bind_hw(const node_loader_hw_t *hw) { g_hw = hw; }
void node_loader_bind_image(const node_loader_image_t *img) { g_img = img; }

// Idle time between reopening SCI9 (8E1) and the first byte.
#ifndef LDR_SETTLE_MS
#define LDR_SETTLE_MS 100U
#endif

static stm_loader_t g_ldr;
static stm_seg_t g_seg[3];
static uint8_t g_opt[STM_OPTION_LEN_G4];
static uint8_t g_buf[STM_LOADER_BUF];
static uint32_t g_wait_ms;
static bool g_running;
static uint32_t g_t0, g_steps, g_runs, g_last_ms;

static bool g_two_stage; // stage 1 (ROM loader, blind) is putting the RAM mini-loader in; stage 2 follows
static void stage2_begin(void);
static void step(void);
static void start(bool commit_only);
static void start_to(bool commit_only, uint32_t addr);

static void on_tx_done(void) {
    never(g_hw->tx_complete);
    after(msec(g_wait_ms), step);
}

static void finish(void) {
    g_hw->loader_end();
    if (g_two_stage) {
        g_two_stage = false;
        stage2_begin();
        return;
    }
    g_running = false;
    g_last_ms = to_msec(get_ticks() - g_t0);
    print("ldr: sent ");
    printDec0(g_ldr.sent);
    print(" bytes in ");
    printDec0(g_steps);
    print(" steps, ");
    printDec0(g_last_ms);
    print(" ms; SCI9 back in bus mode. Check the node with a ping.");
    printCr();
}

static void step(void) {
    uint16_t n;
    if (!stm_loader_next(&g_ldr, g_buf, &n, &g_wait_ms)) {
        finish();
        return;
    }
    g_steps++;
    when(g_hw->tx_complete, on_tx_done);
    g_hw->send(g_buf, n);
}

static void start(bool commit_only) {
    start_to(commit_only, STM_OPTION_ADDR_G4);
}

// Hardware bound, nothing running, the needed images present, and the UART switched to loader mode.
static bool ready(bool need_app, bool need_ram) {
    if (g_hw == NULL) { print("ldr: no loader UART bound\n"); return false; }
    if (need_app && (g_img == NULL || g_img->stub == NULL || g_img->app == NULL)) { print("ldr: no stub/app image bound\n"); return false; }
    if (need_ram && (g_img == NULL || g_img->ram == NULL)) { print("ldr: no RAM loader image bound\n"); return false; }
    if (g_running) { print("ldr: already running\n"); return false; }
    if (!g_hw->loader_begin()) { print("ldr: UART busy or not built for the limb bus\n"); return false; }
    return true;
}

static void start_to(bool commit_only, uint32_t addr) {
    if (!ready(!commit_only, false)) { return; }
    stm_loader_g4_option_block(g_opt, true);
    if (!commit_only) {
        g_seg[0] = (stm_seg_t){ 0x08000000U, g_img->stub, g_img->stub_len };
        g_seg[1] = (stm_seg_t){ 0x08001800U, g_img->app, g_img->app_len };
    }
    g_seg[2] = (stm_seg_t){ addr, g_opt, STM_OPTION_LEN_G4 };
    if (commit_only) {
        stm_loader_init_noerase(&g_ldr, &g_seg[2], 1);
    } else {
        stm_loader_init(&g_ldr, g_seg, 3);
    }
    g_running = true;
    g_steps = 0;
    g_runs++;
    g_t0 = get_ticks();
    print(commit_only ? "ldr-commit: sending the option-byte commit" : "ldr-go: sending the image");
    print(" to the node's ROM loader: ");
    printDec0(stm_loader_total(&g_ldr));
    print(" bytes, blind, paced...");
    printCr();
    after(msec(LDR_SETTLE_MS), step); // let the line idle high after the UART reopen before the first start bit
}

// ── stage 2: the RAM mini-loader (board-NucleoG431/ramload), over the bus with replies ──────────────
// Normal bus mode (8N1, the bus baud); the reply bytes come through the rx hook. One request in
// flight: sent, then a timeout armed when its last byte has left; retried by the host state machine.
static rlh_t g_rlh;
static rlh_seg_t g_rseg[2];
static uint8_t g_rbuf[RLH_REQ_BUF];
static uint32_t g_rto_ms, g_deadline;
static bool g_awaiting;
static uint32_t g_t2;

static void s2_send(void);

static void s2_done(bool ok) {
    g_hw->set_rx_hook(NULL);
    g_awaiting = false;
    g_running = false;
    g_last_ms = to_msec(get_ticks() - g_t0);
    print("ldr2: ");
    print(ok ? "done" : "FAILED");
    print(" in ");
    printDec0(g_last_ms);
    print(" ms (stage 2 ");
    printDec0(to_msec(get_ticks() - g_t2));
    print(" ms), ");
    printDec0(g_rlh.retries_total);
    print(" retries, ");
    printDec0(rlh_written(&g_rlh));
    print("/");
    printDec0(rlh_total(&g_rlh));
    print(" bytes written");
    if (!ok) {
        print("; failed cmd ");
        printDec0(g_rlh.fail_cmd);
        print(" status 0x");
        printHex(g_rlh.fail_status);
    } else if (!g_rlh.boot_acked) {
        print("; BOOT unacknowledged, check with a ping");
    } else {
        print("; node is booting the app, ping it");
    }
    printCr();
}

static void s2_result(int r) {
    if (r == RLH_STEP) { g_awaiting = false; later(s2_send); }
    else if (r == RLH_DONE) { s2_done(true); }
    else if (r == RLH_FAIL) { s2_done(false); }
}

static void s2_rx(uint8_t b) {
    if (g_awaiting) { s2_result(rlh_rx(&g_rlh, b)); }
}

static void s2_timer(void) {
    if (!g_awaiting || get_ticks() < g_deadline) { return; } // stale timer: a newer request has its own
    int r = rlh_timeout(&g_rlh);
    if (r == RLH_PENDING) { g_awaiting = false; later(s2_send); } else { s2_result(r); }
}

static void s2_tx_done(void) {
    never(g_hw->tx_complete);
    g_awaiting = true;
    g_deadline = get_ticks() + msec(g_rto_ms);
    after(msec(g_rto_ms), s2_timer);
}

static void s2_send(void) {
    uint16_t n;
    rlh_request(&g_rlh, g_rbuf, &n, &g_rto_ms);
    when(g_hw->tx_complete, s2_tx_done);
    g_hw->send(g_rbuf, n);
}

static void stage2_begin(void) {
    g_rseg[0] = (rlh_seg_t){ 0x08000000U, g_img->stub, g_img->stub_len };
    g_rseg[1] = (rlh_seg_t){ 0x08001800U, g_img->app, g_img->app_len };
    rlh_init(&g_rlh, g_rseg, 2);
    g_t2 = get_ticks();
    g_hw->set_rx_hook(s2_rx);
    print("ldr2: stage 2, RAM loader over the bus, ");
    printDec0(rlh_total(&g_rlh));
    print(" bytes");
    printCr();
    s2_send();
}

void node_loader_cli_go(void) { start(false); }

// ldr2-go: two-stage load. Stage 1 (blind, ROM loader at the loader baud) writes the RAM mini-loader and
// starts it with Go; stage 2 talks to it at the bus baud with CRC-checked, acknowledged frames.
void node_loader_cli_go2(void) {
    if (!ready(true, true)) { return; }
    g_seg[0] = (stm_seg_t){ 0x20004000U, g_img->ram, g_img->ram_len };
    stm_loader_init_ram_go(&g_ldr, g_seg, 1, 0x20004000U);
    g_two_stage = true;
    g_running = true;
    g_steps = 0;
    g_runs++;
    g_t0 = get_ticks();
    print("ldr2-go: stage 1, RAM loader ");
    printDec0(g_img->ram_len);
    print(" bytes into the node's ROM loader, blind...");
    printCr();
    after(msec(LDR_SETTLE_MS), step);
}
void node_loader_cli_commit(void) { start(true); }
void node_loader_cli_baud(void) {
    uint32_t b = (uint32_t)ret();
    if (g_hw != NULL) { g_hw->loader_set_baud(b); }
}

// ldr-sync: just the autobaud bytes (bench diagnostic: read the node's USART1 BRR over SWD afterwards)
void node_loader_cli_sync(void) {
    if (!ready(false, false)) { return; }
    stm_loader_init_noerase(&g_ldr, g_seg, 0);
    g_running = true; g_steps = 0; g_t0 = get_ticks();
    print("ldr-sync: sending the autobaud bytes\n");
    after(msec(LDR_SETTLE_MS), step); // let the line idle high after the UART reopen before the first start bit
}
// ldr-ramtest: the commit sequence, but the 64 bytes go to RAM at 0x20005000 (bench diagnostic: read it back over SWD)
void node_loader_cli_ramtest(void) { start_to(true, 0x20005000U); }

void node_loader_cli_status(void) {
    print("ldr: runs=");
    printDec0(g_runs);
    print(g_running ? " RUNNING" : " idle");
    print(" last=");
    printDec0(g_last_ms);
    print(" ms steps=");
    printDec0(g_steps);
    if (g_img != NULL) {
        print(" image: stub ");
        printDec0(g_img->stub_len);
        print(" B, app ");
        printDec0(g_img->app_len);
        print(" B, ram loader ");
        printDec0(g_img->ram_len);
        print(" B");
    } else {
        print(" image: none");
    }
    printCr();
}

