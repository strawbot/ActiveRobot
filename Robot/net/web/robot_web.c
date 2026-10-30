// Robot/net/web/robot_web.c — see robot_web.h.

#include <stdint.h>
#include <string.h>

#include "tea.h"
#include "robot_web.h"
#include "robot_files.h"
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

#define MODEL_HDR \
    "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n" \
    "Cache-Control: no-store\r\nConnection: close\r\n\r\n"

static char model_buf[sizeof(MODEL_HDR) + 60 + 6 * 60];
static http_response_t model_resp;

static const http_response_t *handle_model(const char *req, uint16_t len) {
    (void)req; (void)len;
    char *p = put_str(model_buf, MODEL_HDR);
    p = put_str(p, "{\"model\":");   p = put_int(p, robot_model_code());
    p = put_str(p, ",\"name\":\"");  p = put_str(p, robot_model_name());
    p = put_str(p, "\",\"shape\":\""); p = put_str(p, robot_model_shape() == BODY_HEX ? "hex" : "rect");
    p = put_str(p, "\",\"limbs\":"); p = put_int(p, robot_model_limbs());
    p = put_str(p, ",\"mounts\":[");
    bool first = true;
    for (uint8_t limb = 1; limb <= 6; limb++) {
        robot_mount_t m;
        if (!robot_model_mount(limb, &m)) continue;
        if (!first) *p++ = ',';
        first = false;
        p = put_str(p, "{\"limb\":");  p = put_int(p, m.limb);
        p = put_str(p, ",\"side\":");  p = put_int(p, m.side);
        p = put_str(p, ",\"row\":");   p = put_int(p, m.row);
        p = put_str(p, ",\"angle\":"); p = put_int(p, m.angle_deg);
        p = put_str(p, ",\"mirror\":"); *p++ = m.mirror ? '1' : '0';
        *p++ = '}';
    }
    p = put_str(p, "]}");
    model_resp.data   = model_buf;
    model_resp.length = (uint32_t)(p - model_buf);
    return &model_resp;
}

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

    in(msec(ROBOT_WEB_EVENT_MS), events_tick);
}

static void events_connect(void) {
    if (ticking) return;
    ticking = true;
    events_tick();
}

// ── Registration ──────────────────────────────────────────────────────────────

const http_route_t robot_web_routes[] = {
    { "GET", "/",            &robot_page_response, NULL },
    { "GET", "/model",       NULL,                 handle_model },
    { "GET", "/favicon.ico", &http_204,            NULL },
};
const int robot_web_route_count = sizeof(robot_web_routes) / sizeof(robot_web_routes[0]);

void robot_web_init(void) {
    events_chan.on_connect = events_connect;
    http_sse_bind("/events", &events_chan);
    http_server_set_stream_routes(robot_files_routes, robot_files_route_count);
}
