// Robot/io/limb_bus/test/limb_bus_sim_test.c — host simulation of the
// firmware-update protocol (SMA_Limb_Bus_Protocol.md §8.5).
//
// The real limb_bus / node / update-receiver / update-sender sources run
// unmodified, twice (renamed copies, sim_ctl_tu.c and sim_node_tu.c: the
// controller and the node), joined by a modelled 1 Mbaud wire in virtual
// time. The node has a 2 KiB DMA receive ring that a slow flash write can
// lap (the failure measured on the G431), and the wire can drop or corrupt
// bytes and drop acks. Nothing here is a mock of the protocol: the point is
// that real code recovers from real loss.
//
//   cc -std=gnu11 -Wall -Wextra -g -fsanitize=address,undefined \
//      -Istub -I../../../../TimbreOS -I.. limb_bus_sim_test.c \
//      sim_ctl_tu.c sim_node_tu.c -o /tmp/limb_bus_sim && /tmp/limb_bus_sim

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tea.h"
#include "limb_bus.h"
#include "limb_bus_update_receiver.h"
#include "limb_bus_update_sender.h"

// ── the two renamed copies ───────────────────────────────────────────
static limb_bus_t ctl_bus, node_bus; // the controller's and the node's bus
void ctl_limb_bus_init(limb_bus_t *, const limb_bus_hw_t *, bool);
void ctl_limb_bus_feed_rx(limb_bus_t *, uint8_t);
bool ctl_limb_bus_update_send(limb_bus_t *, uint32_t, uint32_t, const uint8_t *, uint32_t, uint32_t,
                              void (*)(const limb_update_send_result_t *));
void ctl_limb_bus_send_fw_status(limb_bus_t *);
void node_limb_bus_init(limb_bus_t *, const limb_bus_hw_t *, bool);
void node_limb_bus_feed_rx(limb_bus_t *, uint8_t);
void node_limb_bus_node_init(limb_bus_t *);
void node_limb_bus_send_maint_frame(limb_bus_t *, uint8_t, const uint8_t *, uint16_t);
void node_limb_bus_update_receiver_bind_hw(const limb_bus_update_hw_t *);
void node_limb_bus_update_receiver_init(uint32_t, uint32_t);
void node_limb_bus_update_status(limb_bus_update_status_t *);
void node_limb_bus_debug_status(void);
limb_bus_t *node_limb_bus_current(void);
uint8_t node_limb_bus_count(void);
limb_bus_t *node_limb_bus_get(uint8_t);

// ── virtual-time scheduler (the tea.h surface limb_bus uses) ─────────
#define MAX_EV 60000
typedef struct {
    uint64_t t, seq;
    void (*fn)(void *);
    void *arg;
    vector te_fn; // set for after() timers, so after()/stop_te() can find them
    bool live;
} ev_t;
static ev_t heap[MAX_EV]; // min-heap on (t, seq); stop_te() just marks entries dead
static int hn;
static uint64_t now_us, seq_ctr;

static bool ev_less(const ev_t *a, const ev_t *b) { return a->t < b->t || (a->t == b->t && a->seq < b->seq); }

static void ev_add(uint64_t t, void (*fn)(void *), void *arg, vector te_fn) {
    if (hn >= MAX_EV) { fprintf(stderr, "event queue full\n"); exit(2); }
    int i = hn++;
    heap[i] = (ev_t){ t, seq_ctr++, fn, arg, te_fn, true };
    while (i > 0 && ev_less(&heap[i], &heap[(i - 1) / 2])) {
        ev_t tmp = heap[i]; heap[i] = heap[(i - 1) / 2]; heap[(i - 1) / 2] = tmp;
        i = (i - 1) / 2;
    }
}
static ev_t ev_pop(void) {
    ev_t top = heap[0];
    heap[0] = heap[--hn];
    int i = 0;
    for (;;) {
        int l = 2 * i + 1, r = l + 1, m = i;
        if (l < hn && ev_less(&heap[l], &heap[m])) m = l;
        if (r < hn && ev_less(&heap[r], &heap[m])) m = r;
        if (m == i) break;
        ev_t tmp = heap[i]; heap[i] = heap[m]; heap[m] = tmp;
        i = m;
    }
    return top;
}
static void call_vec(void *a) { ((vector)a)(); }

void no_action(void) {}
void later(vector a) { ev_add(now_us, call_vec, (void *)a, NULL); }
void stop_te(vector a) {
    for (int i = 0; i < hn; i++) if (heap[i].live && heap[i].te_fn == a) heap[i].live = false;
}
void after(Long t, vector a) {
    stop_te(a); // re-scheduling moves the due date (tea.h)
    ev_add(now_us + (uint64_t)t * 100U, call_vec, (void *)a, a); // 1 tick = 100 us
}
Long get_ticks(void) { return (Long)(now_us / 100U); }

void print(const char *s) { (void)s; }
void printCr(void) {}
void printHex(unsigned int h) { (void)h; }
void printDec0(unsigned int d) { (void)d; }

static bool run_one(uint64_t limit_us) {
    while (hn > 0 && !heap[0].live) ev_pop(); // discard cancelled timers
    if (hn == 0 || heap[0].t > limit_us) return false;
    ev_t e = ev_pop();
    if (e.t > now_us) now_us = e.t;
    e.fn(e.arg);
    return true;
}

// ── the wire ─────────────────────────────────────────────────────────
#define BYTE_US 10U // 1 Mbaud, 10 bits per byte
static uint64_t c2n_idx;                   // absolute controller->node byte index
static uint64_t drop_from, drop_to;        // drop controller->node bytes in [from, to)
static uint64_t flip_at = UINT64_MAX;      // flip one bit of this byte
static int drop_ack_number = -1;           // drop the Nth node->controller frame (0-based)
static int n2c_frames;
static bool kill_after_begin;              // black hole: drop every c2n byte after the first frame
static int tx_drops;                       // frames the sender gave the driver with both slots busy

// node receive ring (the G431's 2 KiB DMA ring) and its consumer
#define RING 2048U
static uint8_t ring[RING];
static uint64_t wpos, rpos, node_free_at, lapped;
static bool draining;

static void node_drain(void);
static bool wake_pending;
static void node_wake(void *a) { (void)a; wake_pending = false; node_drain(); }
// The consumer loop, as the real one: drain the ring until empty, but a
// handler that writes flash keeps the node busy (node_free_at), during
// which bytes pile up in the ring and a wake-up is owed.
static void node_drain(void) {
    if (draining) return;
    if (now_us < node_free_at) {
        if (!wake_pending && rpos < wpos) { wake_pending = true; ev_add(node_free_at, node_wake, NULL, NULL); }
        return;
    }
    draining = true;
    while (rpos < wpos && now_us >= node_free_at) {
        uint8_t b = ring[rpos % RING];
        rpos++;
        node_limb_bus_feed_rx(&node_bus, b); // a flash write inside here pushes node_free_at out
    }
    draining = false;
    if (rpos < wpos && now_us < node_free_at && !wake_pending) { wake_pending = true; ev_add(node_free_at, node_wake, NULL, NULL); }
}
static void node_byte(void *a) {
    ring[wpos % RING] = (uint8_t)(uintptr_t)a;
    wpos++;
    if (wpos - rpos > RING) { // DMA lapped the consumer: the oldest unread bytes are gone
        lapped += wpos - rpos - RING;
        rpos = wpos - RING;
    }
    node_drain();
}
static void ctl_byte(void *a) { ctl_limb_bus_feed_rx(&ctl_bus, (uint8_t)(uintptr_t)a); }

// controller TX driver: one frame on the wire, at most one queued (Nano's)
static bool tx_busy;
static const uint8_t *pend_buf;
static size_t pend_len;
static void tx_start(const uint8_t *buf, size_t len);
static void tx_done(void *a) {
    (void)a;
    if (pend_buf) {
        const uint8_t *b = pend_buf;
        size_t n = pend_len;
        pend_buf = NULL;
        tx_start(b, n);
    } else {
        tx_busy = false;
    }
    later(*ctl_bus.tx_complete_event);
}
static void tx_start(const uint8_t *buf, size_t len) {
    tx_busy = true;
    for (size_t i = 0; i < len; i++, c2n_idx++) {
        uint8_t b = buf[i];
        if (kill_after_begin && c2n_idx >= 21) continue; // BEGIN is 3+16+2 = 21 bytes
        if (c2n_idx >= drop_from && c2n_idx < drop_to) continue;
        if (c2n_idx == flip_at) b ^= 0x40U;
        ev_add(now_us + (uint64_t)(i + 1U) * BYTE_US, node_byte, (void *)(uintptr_t)b, NULL);
    }
    ev_add(now_us + (uint64_t)len * BYTE_US, tx_done, NULL, NULL);
}
static void ctl_send(const uint8_t *buf, size_t len) {
    if (!tx_busy) tx_start(buf, len);
    else if (!pend_buf) { pend_buf = buf; pend_len = len; }
    else tx_drops++;
}
static uint64_t node_tx_free_at;
static void node_send(const uint8_t *buf, size_t len) {
    uint64_t start = now_us > node_free_at ? now_us : node_free_at; // after the flash write that preceded this ack
    if (start < node_tx_free_at) start = node_tx_free_at;            // one UART: frames go out one after another
    node_tx_free_at = start + (uint64_t)len * BYTE_US;
    bool drop = (n2c_frames++ == drop_ack_number);
    if (drop) return;
    for (size_t i = 0; i < len; i++) {
        ev_add(start + (uint64_t)(i + 1U) * BYTE_US, ctl_byte, (void *)(uintptr_t)buf[i], NULL);
    }
}

// ── the node's flash: 60 KiB slot, slow like the G431's ──────────────
#define SLOT (60U * 1024U)
static uint8_t upper[SLOT];
static limb_update_meta_t meta;
static uint32_t prog_us_per_kib, erase_us_per_page;

static void busy(uint64_t us) {
    if (node_free_at < now_us) node_free_at = now_us;
    node_free_at += us;
}
static bool h_erase(uint32_t off, uint32_t len) {
    uint32_t end = ((off + len) + 2047U) & ~2047U;
    memset(upper + off, 0xFF, end - off);
    busy((uint64_t)((end - off) / 2048U) * erase_us_per_page);
    return true;
}
static bool h_write(uint32_t off, const uint8_t *d, uint32_t len) {
    memcpy(upper + off, d, len);
    busy((uint64_t)len * prog_us_per_kib / 1024U);
    return true;
}
static bool h_read(uint32_t off, uint8_t *o, uint32_t len) { memcpy(o, upper + off, len); return true; }
static bool h_read_meta(limb_update_meta_t *o) { *o = meta; return true; }
static bool h_erase_meta(void) { memset(&meta, 0xFF, sizeof meta); busy(erase_us_per_page); return true; }
static bool h_write_meta(const limb_update_meta_t *r) { meta = *r; return true; }

// ── test image + CRC (header crc field read as zero, like the receiver) ─
static uint32_t crc32_raw(uint32_t crc, const uint8_t *d, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        crc ^= d[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
    }
    return crc;
}
static uint8_t image[SLOT];
static uint32_t image_crc(uint32_t size) {
    uint32_t f = LIMB_APP_HEADER_OFFSET + 8U;
    static const uint8_t z[4] = { 0, 0, 0, 0 };
    uint32_t c = crc32_raw(0xFFFFFFFFU, image, f);
    c = crc32_raw(c, z, 4U);
    c = crc32_raw(c, image + f + 4U, size - f - 4U);
    return c ^ 0xFFFFFFFFU;
}

// ── a test case ──────────────────────────────────────────────────────
static limb_update_send_result_t result;
static bool finished;
static void on_done(const limb_update_send_result_t *r) { result = *r; finished = true; }

static const limb_bus_hw_t ctl_hw = { .send = ctl_send };
static const limb_bus_hw_t node_hw = { .send = node_send };

typedef struct {
    const char *name;
    uint32_t size;
    uint8_t node_window;
    uint16_t node_chunk_us;
    bool inject_fake_ack_for_dropped_chunk; // sender believes a chunk landed that did not
    // expectations
    bool want_ok;
    uint32_t min_resends, max_resends; // chunks_sent - chunks_total
    uint32_t min_timeouts, max_timeouts;
    uint32_t min_repairs;
    uint32_t min_fast;
    uint32_t max_lapped;
    uint8_t want_fail;
} tcase_t;

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("    FAIL: " __VA_ARGS__); printf("\n"); failures++; } } while (0)

static void inject_ack(void *a) { // node "acks" chunk a although it never saw it
    uint8_t p[9] = { 0 };
    limb_bus_update_status_t st;
    node_limb_bus_update_status(&st);
    uint32_t off = (uint32_t)(uintptr_t)a, tok = st.token;
    for (int i = 0; i < 4; i++) { p[1 + i] = (uint8_t)(tok >> (8 * i)); p[5 + i] = (uint8_t)(off >> (8 * i)); }
    node_limb_bus_send_maint_frame(&node_bus, LIMB_TYPE_MAINT_FW_ACK, p, 9);
}

static void run_case(const tcase_t *c) {
    // fresh world
    hn = 0;
    now_us = 0; seq_ctr = 0;
    c2n_idx = 0; n2c_frames = 0; tx_drops = 0; tx_busy = false; pend_buf = NULL;
    wpos = rpos = node_free_at = node_tx_free_at = lapped = 0; draining = false; wake_pending = false;
    memset(upper, 0xFF, sizeof upper);
    memset(&meta, 0xFF, sizeof meta);
    prog_us_per_kib = 11000; // the G431's measured ~11 ms/KiB
    erase_us_per_page = 22000;
    finished = false;

    limb_bus_update_hw_t uhw = { .erase_range = h_erase, .write_range = h_write, .read_range = h_read,
        .read_meta = h_read_meta, .erase_meta = h_erase_meta, .write_meta_raw = h_write_meta,
        .window = c->node_window, .chunk_us = c->node_chunk_us };
    ctl_limb_bus_init(&ctl_bus, &ctl_hw, false);
    node_limb_bus_init(&node_bus, &node_hw, true);
    node_limb_bus_node_init(&node_bus);
    node_limb_bus_update_receiver_bind_hw(&uhw);
    node_limb_bus_update_receiver_init(SLOT, 0x01U);

    for (uint32_t i = 0; i < c->size; i++) image[i] = (uint8_t)(i * 2654435761U >> 13);
    uint32_t crc = image_crc(c->size);

    if (c->inject_fake_ack_for_dropped_chunk) ev_add(20000, inject_ack, (void *)(uintptr_t)(9U * 1024U), NULL);
    bool started = ctl_limb_bus_update_send(&ctl_bus, 0x01U, 1U, image, c->size, crc, on_done);
    CHECK(started, "sender refused to start");
    while (!finished && now_us < 60ULL * 1000000ULL && run_one(60ULL * 1000000ULL)) {}

    uint32_t chunks = (c->size + 1023U) / 1024U;
    printf("  %-44s ok=%d fail=%u sent=%u/%u timeouts=%u fast=%u repairs=%u lapped=%lluB window=%u  %u ms  (%u KiB/s)\n",
           c->name, result.ok, result.fail, (unsigned)result.chunks_sent, (unsigned)chunks,
           (unsigned)result.timeouts, (unsigned)result.fast_resends, (unsigned)result.repairs, (unsigned long long)lapped,
           result.window, (unsigned)result.total_ms,
           result.total_ms ? (unsigned)((uint64_t)c->size * 1000U / result.total_ms / 1024U) : 0U);

    CHECK(finished, "never finished");
    CHECK(result.ok == c->want_ok, "ok=%d, wanted %d", result.ok, c->want_ok);
    if (!c->want_ok) CHECK(result.fail == c->want_fail, "fail code %u, wanted %u", result.fail, c->want_fail);
    uint32_t resends = result.chunks_sent > chunks ? result.chunks_sent - chunks : 0;
    CHECK(resends >= c->min_resends && resends <= c->max_resends, "resends %u not in [%u,%u]", resends, c->min_resends, c->max_resends);
    CHECK(result.timeouts >= c->min_timeouts && result.timeouts <= c->max_timeouts, "timeouts %u not in [%u,%u]", result.timeouts, c->min_timeouts, c->max_timeouts);
    CHECK(result.fast_resends >= c->min_fast, "fast resends %u < %u", (unsigned)result.fast_resends, c->min_fast);
    CHECK(result.repairs >= c->min_repairs, "repairs %u < %u", result.repairs, c->min_repairs);
    CHECK(lapped <= c->max_lapped, "ring lapped %llu bytes (max %u)", (unsigned long long)lapped, c->max_lapped);
    CHECK(tx_drops == 0, "sender overran the driver's 2-frame TX queue %d times", tx_drops);
    if (c->want_ok) {
        CHECK(memcmp(upper, image, c->size) == 0, "staged image differs from what was sent");
        CHECK(meta.magic == LIMB_UPDATE_META_MAGIC && meta.size == c->size && meta.crc32 == crc, "commit record wrong");
    } else {
        CHECK(meta.magic != LIMB_UPDATE_META_MAGIC, "a failed transfer must not leave a commit record");
    }
}

// ── parser: a damaged region must not swallow the good frames behind it ──
static int parsed;
static void count_frame(void) { parsed++; }

static void test_parser(void) {
    printf("  parser resync\n");
    node_limb_bus_init(&node_bus, &node_hw, true);
    when(node_bus.maint_frame_event, count_frame);

    // 5-byte STATUS request frame: TYPE LEN_LO LEN_HI CRC16 (CCITT-FALSE over the first 3)
    uint8_t st[5] = { LIMB_TYPE_MAINT_FW_STATUS, 0, 0, 0, 0 };
    uint16_t crc = 0xFFFF;
    for (int i = 0; i < 3; i++) {
        crc ^= (uint16_t)st[i] << 8;
        for (int b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    st[3] = (uint8_t)crc; st[4] = (uint8_t)(crc >> 8);

    // A chunk frame that starts (TYPE=CHUNK, LEN=1032) and is cut off after
    // 100 bytes, then three good frames, then enough zeros to "complete" the
    // phantom frame: the old assembler discarded the lot.
    parsed = 0;
    node_limb_bus_feed_rx(&node_bus, LIMB_TYPE_MAINT_FW_CHUNK);
    node_limb_bus_feed_rx(&node_bus, 0x08); node_limb_bus_feed_rx(&node_bus, 0x04); // LEN = 1032
    for (int i = 0; i < 97; i++) node_limb_bus_feed_rx(&node_bus, (uint8_t)(0x55 + i));
    for (int k = 0; k < 3; k++) for (int i = 0; i < 5; i++) node_limb_bus_feed_rx(&node_bus, st[i]);
    for (int i = 0; i < 1100; i++) node_limb_bus_feed_rx(&node_bus, 0x00);
    CHECK(parsed == 3, "after a truncated frame, %d of 3 following good frames were delivered", parsed);

    // garbage between good frames
    parsed = 0;
    for (int k = 0; k < 4; k++) {
        for (int i = 0; i < 7; i++) node_limb_bus_feed_rx(&node_bus, (uint8_t)(0x13 + i * 17)); // looks like frame starts
        for (int i = 0; i < 5; i++) node_limb_bus_feed_rx(&node_bus, st[i]);
    }
    for (int i = 0; i < 1100; i++) node_limb_bus_feed_rx(&node_bus, 0x00);
    CHECK(parsed == 4, "garbage between frames: %d of 4 good frames delivered", parsed);
}

// ── several buses side by side (the six-limb controller): each keeps its own assembler, last
// frame and events, and limb_bus_current() names the bus whose handler is running ──
static limb_bus_t bus_a, bus_b;
static int seen_a, seen_b;
static limb_bus_t *cur_a, *cur_b;
static void on_a(void) { seen_a++; cur_a = node_limb_bus_current(); }
static void on_b(void) { seen_b++; cur_b = node_limb_bus_current(); }

static void feed_ping_reply(limb_bus_t *b, uint8_t fc) { // controller role: a PING reply is TYPE FC h f v CRC8
    uint8_t f[6] = { LIMB_TYPE_PING, fc, 1, 2, 3, 0 };
    uint8_t crc = 0;
    for (int i = 0; i < 5; i++) { crc ^= f[i]; for (int k = 0; k < 8; k++) crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x07) : (uint8_t)(crc << 1); }
    f[5] = crc;
    for (int i = 0; i < 6; i++) node_limb_bus_feed_rx(b, f[i]);
}

static void test_two_buses(void) {
    printf("  two buses side by side\n");
    node_limb_bus_init(&bus_a, &ctl_hw, false);
    node_limb_bus_init(&bus_b, &ctl_hw, false);
    CHECK(node_limb_bus_get(node_limb_bus_count() - 1) == &bus_b, "bus_b not last in the table");
    when(bus_a.frame_event, on_a);
    when(bus_b.frame_event, on_b);
    seen_a = seen_b = 0;
    feed_ping_reply(&bus_a, 7);
    CHECK(seen_a == 1 && seen_b == 0, "frame on bus A fired A %d, B %d", seen_a, seen_b);
    feed_ping_reply(&bus_b, 9);
    CHECK(seen_a == 1 && seen_b == 1, "frame on bus B fired A %d, B %d", seen_a, seen_b);
    CHECK(cur_a == &bus_a && cur_b == &bus_b, "limb_bus_current() named the wrong bus");
    CHECK(node_limb_bus_get(0) != NULL, "no bus registered");
    CHECK(bus_a.last_frame.frame_cnt == 7 && bus_b.last_frame.frame_cnt == 9, "last frames mixed up: %d %d",
          bus_a.last_frame.frame_cnt, bus_b.last_frame.frame_cnt);
    // half a frame on A must not disturb B's assembler
    node_limb_bus_feed_rx(&bus_a, LIMB_TYPE_PING); node_limb_bus_feed_rx(&bus_a, 11);
    feed_ping_reply(&bus_b, 10);
    CHECK(seen_b == 2 && seen_a == 1, "B was disturbed by a partial frame on A");
    never(bus_a.frame_event); never(bus_b.frame_event);
}

int main(void) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("limb_bus protocol simulation (1 Mbaud wire, node ring %u B, flash 11 ms/KiB program, 22 ms/page erase)\n", RING);
    test_parser();
    test_two_buses();

    printf("transfers:\n");
    // fields: name size window chunk_us fake_ack | ok min_resends max_resends min_timeouts max_timeouts min_repairs min_fast max_lapped fail
    // Nothing wrong with the wire: the node's own advertised limits keep it lossless.
    run_case(&(tcase_t){ "clean, node window 2 (G431), 36 KiB", 36 * 1024, 2, 11500, false,
                         true, 0, 0, 0, 0, 0, 0, 0, 0 });
    run_case(&(tcase_t){ "clean, node window 1 (stop-and-wait)", 36 * 1024, 1, 0xFFFF, false,
                         true, 0, 0, 0, 0, 0, 0, 0, 0 });
    // A node that overstates what it can take: the ring laps, a chunk is lost,
    // the sender resends it and backs off, and the image still arrives intact.
    run_case(&(tcase_t){ "node LIES: window 8 -> ring laps, recovers", 36 * 1024, 8, 5000, false,
                         true, 1, 1000, 0, 100, 0, 1, 1u << 30, 0 });

    // Wire faults at window 2. A later chunk's ack exposes the loss: resent at once.
    drop_from = 1500; drop_to = 1600; // inside chunk 1's frame
    run_case(&(tcase_t){ "100 B lost mid-chunk", 36 * 1024, 2, 11500, false,
                         true, 1, 3, 0, 0, 0, 1, 0, 0 });
    drop_from = drop_to = 0;
    flip_at = 5000;
    run_case(&(tcase_t){ "one corrupted byte", 36 * 1024, 2, 11500, false,
                         true, 1, 3, 0, 0, 0, 1, 0, 0 });
    flip_at = UINT64_MAX;
    drop_ack_number = 6;
    run_case(&(tcase_t){ "one ack lost", 36 * 1024, 2, 11500, false,
                         true, 1, 3, 0, 0, 0, 1, 0, 0 });
    drop_ack_number = -1;
    // The LAST chunk lost, or its ack: no later ack to expose it, so the timeout path.
    drop_from = 21 + 35 * 1037 + 100; drop_to = drop_from + 100;
    run_case(&(tcase_t){ "last chunk lost -> timeout path", 36 * 1024, 2, 11500, false,
                         true, 1, 2, 1, 2, 0, 0, 0, 0 });
    drop_from = drop_to = 0;
    drop_ack_number = 36; // BEGIN's ack is frame 0, chunk 35's is frame 36
    run_case(&(tcase_t){ "last ack lost -> timeout path", 36 * 1024, 2, 11500, false,
                         true, 1, 2, 1, 2, 0, 0, 0, 0 });
    drop_ack_number = -1;

    // The sender thinks chunk 9 landed (a spurious ack at 20 ms, before it is
    // sent, so it skips it): END reports INCOMPLETE, STATUS shows the hole,
    // only chunk 9 is sent -- no restart.
    run_case(&(tcase_t){ "fake ack -> END incomplete -> STATUS repair", 36 * 1024, 2, 11500, true,
                         true, 0, 1, 0, 0, 1, 0, 0, 0 });

    kill_after_begin = true;
    run_case(&(tcase_t){ "node goes silent after BEGIN", 36 * 1024, 2, 11500, false,
                         false, 0, 100, 5, 20, 0, 0, 0, LIMB_SEND_NO_ANSWER });
    kill_after_begin = false;

    printf(failures ? "\n%d CHECK(S) FAILED\n" : "\nall checks passed\n", failures);
    return failures ? 1 : 0;
}
