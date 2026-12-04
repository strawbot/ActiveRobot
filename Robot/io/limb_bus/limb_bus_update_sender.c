// Robot/io/limb_bus/limb_bus_update_sender.c — see the header.

#include "limb_bus_update_sender.h"

#include "clocks.h" // get_ticks(), to_msec()
#include "limb_bus.h"
#include "tea.h"

#define BEGIN_TIMEOUT_MS  3000U // the node may have to erase its whole slot first
#define CHUNK_TIMEOUT_MS   300U // no ack progress for this long = loss
#define END_TIMEOUT_MS    2000U // whole-image CRC read-back, maybe a meta erase
#define STATUS_TIMEOUT_MS  500U
#define MAX_TIMEOUTS_IN_A_ROW 5U
#define MAX_REQUEST_RETRIES  2U // BEGIN/END/STATUS: resends before giving up
#define MAX_REPAIR_ROUNDS     3U
#define WINDOW_MAX            8U // most chunks tracked in flight, whatever the node advertises
#define TX_SLOTS              2U // the driver holds one frame on the wire and one queued

typedef enum { S_IDLE, S_BEGIN, S_SEND, S_END, S_STATUS } state_t;
static state_t state;

static uint32_t g_module_type, g_fw_version, g_size, g_crc;
static const uint8_t *g_image;
static void (*g_done)(const limb_update_send_result_t *);
static limb_update_send_result_t g_res;

static uint32_t g_token;
static uint16_t g_n;                  // chunks in the image
static uint8_t g_acked[LIMB_FW_MAX_CHUNKS / 8U];
static uint16_t g_acked_count;
static uint16_t g_next;               // next chunk to consider sending
static uint16_t g_inflight[WINDOW_MAX];
static uint32_t g_inflight_seq[WINDOW_MAX]; // send order, to tell which unacked chunks an ack proves lost
static uint32_t g_send_seq;
static uint8_t g_nin;                 // sent, not yet acked
static uint8_t g_cwnd, g_window;      // current / node-advertised window
static uint8_t g_round_acks;          // clean acks since the window last changed
static uint8_t g_on_wire;             // chunk frames handed to the driver, not yet transmitted
static uint8_t g_other_on_wire;       // BEGIN/END/STATUS requests likewise (their TX events are not chunk credit)
static uint8_t g_timeouts_in_a_row;
static uint8_t g_req_retries;         // resends of the current BEGIN/END/STATUS request
static bool g_end_was_crc;            // last END failed on CRC, not on missing chunks
static Long g_start_ticks;

static void on_timeout(void);
static void on_frame(void);
static void on_txc(void);
static void finish(void);
static void report(void);

static bool is_acked(uint16_t i) { return (g_acked[i / 8U] >> (i % 8U)) & 1U; }
static void set_acked(uint16_t i) { g_acked[i / 8U] |= (uint8_t)(1U << (i % 8U)); }

static bool in_flight(uint16_t i) {
    for (uint8_t k = 0; k < g_nin; k++) if (g_inflight[k] == i) return true;
    return false;
}

// Remove chunk i from the in-flight set; returns its send sequence number
// (0 if it was not in flight).
static uint32_t drop_inflight(uint16_t i) {
    for (uint8_t k = 0; k < g_nin; k++) {
        if (g_inflight[k] == i) {
            uint32_t seq = g_inflight_seq[k];
            g_nin--;
            g_inflight[k] = g_inflight[g_nin];
            g_inflight_seq[k] = g_inflight_seq[g_nin];
            return seq;
        }
    }
    return 0;
}

static limb_bus_t *g_bus; // the bus of the running transfer (one transfer at a time, whichever bus)

static void fail(uint8_t why) {
    g_res.ok = false;
    g_res.fail = why;
    finish();
}

static void finish(void) {
    stop_te(on_timeout);
    never(g_bus->maint_frame_event);
    never(g_bus->tx_complete_event);
    state = S_IDLE;
    g_res.total_ms = (uint32_t)to_msec(get_ticks() - g_start_ticks);
    later(report); // hand the result over from the action queue, not from inside the rx scan
}

static void report(void) {
    if (g_done) g_done(&g_res);
}

static void send_request(void (*send)(void)) {
    g_other_on_wire++;
    send();
}

static void send_begin_req(void) {
    limb_bus_send_fw_begin(g_bus, g_module_type, g_fw_version, g_size, g_crc);
}
static void send_end_req(void) { limb_bus_send_fw_end(g_bus, g_token); }
static void send_status_req(void) { limb_bus_send_fw_status(g_bus); }

// Hand the driver as many chunks as the window and its TX queue allow.
static void pump(void) {
    while (g_nin < g_cwnd && g_on_wire < TX_SLOTS) {
        while (g_next < g_n && (is_acked(g_next) || in_flight(g_next))) g_next++;
        if (g_next >= g_n) return;
        uint32_t off = (uint32_t)g_next * LIMB_MAINT_CHUNK_MAX;
        uint32_t len = g_size - off;
        if (len > LIMB_MAINT_CHUNK_MAX) len = LIMB_MAINT_CHUNK_MAX;
        g_inflight[g_nin] = g_next;
        g_inflight_seq[g_nin] = ++g_send_seq;
        g_nin++;
        g_next++;
        g_on_wire++;
        g_res.chunks_sent++;
        limb_bus_send_fw_chunk(g_bus, g_token, off, &g_image[off], (uint16_t)len);
    }
}

// Back to a clean slate for (re)sending: nothing in flight, resume from the
// lowest unacked chunk. Used after a timeout and after a STATUS repair.
static void restart_sending(void) {
    g_nin = 0;
    g_next = 0;
    g_on_wire = 0;
    g_cwnd = 1;          // backoff; ramps back up per clean window
    g_round_acks = 0;
    state = S_SEND;
    after(msec(CHUNK_TIMEOUT_MS), on_timeout);
    pump();
}

static void send_end(void) {
    state = S_END;
    g_req_retries = 0;
    after(msec(END_TIMEOUT_MS), on_timeout);
    send_request(send_end_req);
}

static void on_timeout(void) {
    switch (state) {
    case S_BEGIN:
    case S_END:
    case S_STATUS:
        // A lost request or reply: resend it (all three are safe to repeat;
        // a repeated BEGIN simply starts a fresh session) before giving up.
        if (++g_req_retries > MAX_REQUEST_RETRIES) { fail(LIMB_SEND_NO_ANSWER); break; }
        g_other_on_wire = 0;
        if (state == S_BEGIN) { after(msec(BEGIN_TIMEOUT_MS), on_timeout); send_request(send_begin_req); }
        else if (state == S_END) { after(msec(END_TIMEOUT_MS), on_timeout); send_request(send_end_req); }
        else { after(msec(STATUS_TIMEOUT_MS), on_timeout); send_request(send_status_req); }
        break;
    case S_SEND:
        g_res.timeouts++;
        if (++g_timeouts_in_a_row > MAX_TIMEOUTS_IN_A_ROW) { fail(LIMB_SEND_NO_ANSWER); break; }
        g_other_on_wire = 0; // 300 ms on, the wire has long drained: don't trust a TX count that may have missed an event
        restart_sending();
        break;
    default:
        break;
    }
}

static void on_txc(void) {
    if (g_other_on_wire) { g_other_on_wire--; return; } // a request's TX event, not chunk credit
    if (g_on_wire) g_on_wire--;
    if (state == S_SEND) pump();
}

static void on_ack(const limb_fw_ack_t *a) {
    switch (state) {
    case S_BEGIN:
        if (a->status != LIMB_FW_OK || !a->has_limits) {
            g_res.last_status = a->status;
            fail(LIMB_SEND_BEGIN_REFUSED);
            return;
        }
        g_token = a->token;
        g_window = a->window ? a->window : 1U;
        if (g_window > WINDOW_MAX) g_window = WINDOW_MAX;
        g_res.window = g_window;
        g_res.chunk_us = a->chunk_us;
        g_n = (uint16_t)((g_size + LIMB_MAINT_CHUNK_MAX - 1U) / LIMB_MAINT_CHUNK_MAX);
        g_res.chunks_total = g_n;
        g_acked_count = 0;
        for (uint16_t i = 0; i < sizeof(g_acked); i++) g_acked[i] = 0;
        restart_sending();
        g_cwnd = g_window; // the node said how many it can take: start there
        pump();
        break;

    case S_SEND: {
        if (a->token != g_token) return; // a stale session's reply
        if (a->status != LIMB_FW_OK) {
            g_res.last_status = a->status;
            fail(LIMB_SEND_NODE_ERROR);
            return;
        }
        if (a->offset % LIMB_MAINT_CHUNK_MAX != 0U) return;
        uint32_t idx = a->offset / LIMB_MAINT_CHUNK_MAX;
        if (idx >= g_n || is_acked((uint16_t)idx)) return; // duplicate or late: harmless
        set_acked((uint16_t)idx);
        g_acked_count++;
        uint32_t seq = drop_inflight((uint16_t)idx);
        g_timeouts_in_a_row = 0;
        // The wire and the node are both in order, so an ack for a chunk sent
        // after an unacked one proves the earlier chunk was lost (or its ack
        // was): resend it now rather than holding a window slot until the
        // timeout. A lost ack just costs one harmless duplicate write.
        bool lost_found = false;
        for (uint8_t k = 0; seq && k < g_nin; ) {
            if (g_inflight_seq[k] < seq) {
                if (g_inflight[k] < g_next) g_next = g_inflight[k];
                g_nin--;
                g_inflight[k] = g_inflight[g_nin];
                g_inflight_seq[k] = g_inflight_seq[g_nin];
                lost_found = true;
            } else {
                k++;
            }
        }
        if (lost_found) { g_res.fast_resends++; g_cwnd = 1; g_round_acks = 0; }
        after(msec(CHUNK_TIMEOUT_MS), on_timeout); // progress: re-arm
        if (g_cwnd < g_window && ++g_round_acks >= g_cwnd) {
            g_cwnd = (uint8_t)((g_cwnd * 2U > g_window) ? g_window : g_cwnd * 2U);
            g_round_acks = 0;
        }
        if (g_acked_count == g_n) send_end();
        else pump();
        break;
    }

    case S_END:
        if (a->token != g_token) return;
        if (a->status == LIMB_FW_OK) {
            g_res.ok = true;
            g_res.fail = LIMB_SEND_OK;
            finish();
            return;
        }
        g_res.last_status = a->status;
        g_end_was_crc = (a->status == LIMB_FW_ERR_CRC);
        if ((a->status != LIMB_FW_ERR_INCOMPLETE && a->status != LIMB_FW_ERR_CRC) ||
            ++g_res.repairs > MAX_REPAIR_ROUNDS) {
            fail(LIMB_SEND_END_FAILED);
            return;
        }
        state = S_STATUS;
        g_req_retries = 0;
        after(msec(STATUS_TIMEOUT_MS), on_timeout);
        send_request(send_status_req);
        break;

    default:
        break;
    }
}

static void on_status(const limb_fw_status_t *st) {
    if (state != S_STATUS) return;
    if (!st->session_open || st->token != g_token || st->nchunks != g_n) {
        fail(LIMB_SEND_END_FAILED); // the node lost the session; only a fresh BEGIN helps
        return;
    }
    // The node's bitmap is the truth: adopt it, then resend only the holes.
    g_acked_count = 0;
    for (uint16_t i = 0; i < g_n; i++) {
        if ((st->bitmap[i / 8U] >> (i % 8U)) & 1U) {
            set_acked(i);
            g_acked_count++;
        } else {
            g_acked[i / 8U] &= (uint8_t)~(1U << (i % 8U));
        }
    }
    if (g_acked_count == g_n) {
        // Every chunk held, yet the image CRC fails: re-sending cannot
        // overwrite already-programmed flash. Only a fresh BEGIN can fix it.
        if (g_end_was_crc) { fail(LIMB_SEND_END_FAILED); return; }
        send_end();
        return;
    }
    restart_sending();
}

static void on_frame(void) {
    const limb_bus_maint_frame_t *f = limb_bus_last_maint_frame(g_bus);
    limb_fw_ack_t a;
    limb_fw_status_t st;
    if (limb_bus_parse_fw_ack(f, &a)) on_ack(&a);
    else if (limb_bus_parse_fw_status(f, &st)) on_status(&st);
}

bool limb_bus_update_send(limb_bus_t *b, uint32_t module_type, uint32_t fw_version,
                          const uint8_t *image, uint32_t size, uint32_t whole_image_crc32,
                          void (*done)(const limb_update_send_result_t *result)) {
    if (state != S_IDLE) return false;
    g_bus = b;
    g_module_type = module_type;
    g_fw_version = fw_version;
    g_image = image;
    g_size = size;
    g_crc = whole_image_crc32;
    g_done = done;
    g_res = (limb_update_send_result_t){ .ok = false };
    g_timeouts_in_a_row = 0;
    g_other_on_wire = 0;
    g_on_wire = 0;
    g_start_ticks = get_ticks();
    state = S_BEGIN;
    g_req_retries = 0;
    when(b->maint_frame_event, on_frame);
    when(b->tx_complete_event, on_txc);
    after(msec(BEGIN_TIMEOUT_MS), on_timeout);
    send_request(send_begin_req);
    return true;
}

bool limb_bus_update_send_busy(void) {
    return state != S_IDLE;
}
