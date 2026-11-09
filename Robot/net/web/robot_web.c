// Robot/net/web/robot_web.c — see robot_web.h.

#include <stdint.h>
#include <string.h>

#include "tea.h"
#include "robot_web.h"
#include "robot_files.h"
#include "web_slice.h"
#include "robot_model.h"
#include "posture.h"
#include "muscle.h"

// ── Tiny text builder ─────────────────────────────────────────────────────────
// No printf: append into a caller's buffer. Callers size the buffer for their
// worst case, so there is no bounds checking here.

static char *put_str(char *p, const char *s) {
    while (*s) *p++ = *s++;
    return p;
}

static char *put_int(char *p, int v) {
    char tmp[12];
    unsigned u = v < 0 ? 0u - (unsigned)v : (unsigned)v;
    int n = 0;
    do { tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    if (v < 0) *p++ = '-';
    while (n) *p++ = tmp[--n];
    return p;
}

static int tenths(float deg) {
    return (int)(deg * 10.0f + (deg < 0.0f ? -0.5f : 0.5f));
}

// ── GET /model ────────────────────────────────────────────────────────────────
// {"model":2,"name":"hex6","shape":"hex","limbs":6,
//  "mounts":[{"limb":1,"side":1,"row":0,"angle":30,"mirror":0},...]}
//
// Generated a piece at a time (web_slice.h) instead of built into a buffer of its own. The
// model code is read once, when the request starts, so a response describes one model even
// if `body!` runs while it is being sent; one /model response at a time.

static const char model_header_text[] =
    "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n"
    "Cache-Control: no-store\r\nConnection: close\r\n\r\n";
static const http_response_t model_header = { model_header_text, sizeof(model_header_text) - 1 };

static const char busy_text[] = "HTTP/1.0 503 Service Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
static const http_response_t resp_busy = { busy_text, sizeof(busy_text) - 1 };

static uint8_t model_snap;     // the model code this response describes
static bool    model_busy;

static int model_read(uint32_t offset, uint8_t *buf, uint16_t max) {
    slice_t s;
    slice_init(&s, buf, max, offset);
    slice_str(&s, "{\"model\":");   slice_num(&s, model_snap);
    slice_str(&s, ",\"name\":\"");  slice_str(&s, robot_model_name_of(model_snap));
    body_shape_t shape = robot_model_shape_of(model_snap);
    slice_str(&s, "\",\"shape\":\"");
    slice_str(&s, shape == BODY_HEX ? "hex" : shape == BODY_OCT ? "oct" : "rect");
    slice_str(&s, "\",\"limbs\":"); slice_num(&s, robot_model_limbs_of(model_snap));
    slice_str(&s, ",\"mounts\":[");
    bool first = true;
    for (uint8_t limb = 1; limb <= 6; limb++) {
        robot_mount_t m;
        if (!robot_model_mount_of(model_snap, limb, &m)) continue;
        if (!first) slice_ch(&s, ',');
        first = false;
        slice_str(&s, "{\"limb\":");  slice_num(&s, m.limb);
        slice_str(&s, ",\"side\":");  slice_int(&s, m.side);
        slice_str(&s, ",\"row\":");   slice_num(&s, m.row);
        slice_str(&s, ",\"angle\":"); slice_int(&s, m.angle_deg);
        slice_str(&s, ",\"mirror\":"); slice_ch(&s, m.mirror ? '1' : '0');
        slice_ch(&s, '}');
    }
    slice_str(&s, "]}");
    return s.n;
}

static const http_response_t *model_begin(const char *url, uint32_t content_length) {
    (void)content_length;
    if (strncmp(url, "/model", 6) != 0 || (url[6] != '\0' && url[6] != '?')) return &http_404;
    if (model_busy) return &resp_busy;
    model_busy = true;
    model_snap = robot_model_code();
    return NULL;
}

static const http_response_t *model_end(http_stream_read_fn *source) {
    *source = model_read;
    return &model_header;
}

static void model_finish(void) { model_busy = false; }

static const http_stream_route_t model_routes[] = {
    { "GET", "/model", model_begin, NULL, model_end, model_finish },
};

// ── GET /events ───────────────────────────────────────────────────────────────

static http_sse_chan_t events_chan;
static bool            ticking;

static void events_tick(void) {
    if (!events_chan.pcb) { ticking = false; return; }   // client left: stop until the next one

    char buf[8 + 64 + MUSCLE_COUNT * 4 + 4];
    bool ok = posture_valid();
    char *p = put_str(buf, "data: {\"r\":");
    p = put_int(p, ok ? tenths(posture_roll()) : 0);
    p = put_str(p, ",\"p\":");  p = put_int(p, ok ? tenths(posture_pitch()) : 0);
    p = put_str(p, ",\"v\":");  *p++ = ok ? '1' : '0';
    p = put_str(p, ",\"t\":");  *p++ = posture_tipped() ? '1' : '0';
    p = put_str(p, ",\"g\":");  p = put_int(p, robot_model_code());
    p = put_str(p, ",\"m\":[");
    for (uint8_t m = 1; m <= MUSCLE_COUNT; m++) {
        if (m > 1) *p++ = ',';
        p = put_int(p, muscle_get(m));
    }
    p = put_str(p, "]}\n\n");
    http_sse_push(&events_chan, buf, (uint16_t)(p - buf));

    after(msec(ROBOT_WEB_EVENT_MS), events_tick);   // after(), not in(): in() would run this inside the timer interrupt, and lwIP must only be called from the main loop
}

static void events_connect(void) {
    if (ticking) return;
    ticking = true;
    events_tick();
}

// ── Registration ──────────────────────────────────────────────────────────────

const http_route_t robot_web_routes[] = {
    { "GET", "/",            &robot_page_response, NULL },
    { "GET", "/favicon.ico", &http_204,            NULL },
};
const int robot_web_route_count = sizeof(robot_web_routes) / sizeof(robot_web_routes[0]);

void robot_web_init(void) {
    events_chan.on_connect = events_connect;
    http_sse_bind("/events", &events_chan);
    http_server_add_stream_routes(model_routes, 1);
    http_server_add_stream_routes(robot_files_routes, robot_files_route_count);
}
