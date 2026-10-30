// Robot/net/web/robot_files.c — see robot_files.h.

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "tea.h"
#include "robot_files.h"
#include "web_slice.h"
#include "fs.h"

// ── Answers without a body ───────────────────────────────────────────────────

#define STATUS(var, line) \
    static const char var##_text[] = "HTTP/1.0 " line "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"; \
    static const http_response_t var = { var##_text, sizeof(var##_text) - 1 }

STATUS(r201, "201 Created");
STATUS(r204, "204 No Content");
STATUS(r400, "400 Bad Request");
STATUS(r404, "404 Not Found");
STATUS(r500, "500 Internal Server Error");
STATUS(r503, "503 Service Unavailable");
STATUS(r507, "507 Insufficient Storage");

// "Not now": the store is compacting, ask again.
static const char r503_retry_text[] =
    "HTTP/1.0 503 Service Unavailable\r\nRetry-After: 1\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
static const http_response_t r503_retry = { r503_retry_text, sizeof(r503_retry_text) - 1 };

// ── One transfer at a time ───────────────────────────────────────────────────

typedef enum { OP_NONE, OP_LIST, OP_DOWNLOAD, OP_UPLOAD } op_t;

static op_t    op;
static char    name[FS_NAME_MAX];     // the file being downloaded or uploaded
static bool    upload_failed;         // a flash write failed part way

static bool take(op_t what) {
    if (op != OP_NONE) return false;
    op = what;
    return true;
}

// Called once after every accepted request, however it ended.
static void finish(void) {
    if (op == OP_UPLOAD) fs_write_abort();     // a no-op when the upload completed
    op = OP_NONE;
}

// ── Names ────────────────────────────────────────────────────────────────────

// url is "/fs/<name>": copy <name> into `name` if it is a legal file name.
static bool parse_name(const char *url) {
    const char *p = url + 4;
    size_t n = strlen(p);
    if (n == 0 || n >= FS_NAME_MAX) return false;
    for (size_t i = 0; i < n; i++) {
        char c = p[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    memcpy(name, p, n + 1);
    return true;
}

static bool is_file_url(const char *url) { return strncmp(url, "/fs/", 4) == 0; }

static bool file_size(const char *file, uint32_t *size) {
    char n[FS_NAME_MAX];
    uint32_t s;
    for (uint32_t i = 0; fs_entry(i, n, &s); i++) {
        if (strcmp(n, file) == 0) { *size = s; return true; }
    }
    return false;
}

// ── Text for the listing ─────────────────────────────────────────────────────
// Generated afresh for every piece the engine asks for (see web_slice.h): no buffer for the
// whole listing, and the cost is nothing at 32 files.

static int list_read(uint32_t offset, uint8_t *buf, uint16_t max) {
    slice_t s;
    slice_init(&s, buf, max, offset);
    uint32_t files, maxf, used, total, freen;
    if (!fs_stats(&files, &maxf, &used, &total, &freen)) return -1;

    slice_str(&s, "{\"files\":[");
    char n[FS_NAME_MAX]; uint32_t size;
    for (uint32_t i = 0; fs_entry(i, n, &size); i++) {
        if (i) slice_ch(&s, ',');
        slice_str(&s, "{\"name\":"); slice_json(&s, n);
        slice_str(&s, ",\"size\":"); slice_num(&s, size);
        slice_ch(&s, '}');
    }
    slice_str(&s, "],\"used\":");  slice_num(&s, used);
    slice_str(&s, ",\"total\":");  slice_num(&s, total);
    slice_str(&s, ",\"free\":");   slice_num(&s, total - used);
    slice_str(&s, ",\"max\":");    slice_num(&s, maxf);
    slice_ch(&s, '}');
    return s.n;
}

// A download is its own header followed by the file, both produced here: the header carries
// the name and size, so it is regenerated per piece rather than kept.
static uint32_t dl_size;

static void dl_header(slice_t *s) {
    slice_str(s, "HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: ");
    slice_num(s, dl_size);
    slice_str(s, "\r\nContent-Disposition: attachment; filename=\"");
    slice_str(s, name);
    slice_str(s, "\"\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
}

static int dl_read(uint32_t offset, uint8_t *buf, uint16_t max) {
    slice_t s;
    slice_init(&s, buf, max, offset);
    dl_header(&s);
    uint32_t hlen = s.total;
    if (offset >= hlen) return fs_read(name, offset - hlen, buf, max);   // header already sent
    if (s.n < max) {                                                      // header ends in this piece
        int r = fs_read(name, 0, buf + s.n, (uint32_t)(max - s.n));
        if (r < 0) return -1;
        return (int)s.n + r;
    }
    return s.n;
}

// ── GET ──────────────────────────────────────────────────────────────────────

static const http_response_t *get_begin(const char *url, uint32_t content_length) {
    (void)content_length;
    if (url[3] == '\0' || url[3] == '?') return take(OP_LIST) ? NULL : &r503;   // "/fs" (query ignored)

    if (!is_file_url(url) || !parse_name(url)) return &r400;
    if (!file_size(name, &dl_size)) return &r404;
    return take(OP_DOWNLOAD) ? NULL : &r503;
}

static const char list_header_text[] =
    "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
static const http_response_t list_header = { list_header_text, sizeof(list_header_text) - 1 };

static const char empty_text[] = "";
static const http_response_t empty_resp = { empty_text, 0 };

static const http_response_t *get_end(http_stream_read_fn *source) {
    if (op == OP_LIST) {
        *source = list_read;
        return &list_header;
    }
    *source = dl_read;            // header and file both come from the source
    return &empty_resp;
}

// ── PUT ──────────────────────────────────────────────────────────────────────

// Compacting the store is a run of flash erases, and this callback sits on top
// of lwIP's receive path and a small stack. So begin never compacts: when the
// upload fits only after a compaction it answers 503 + Retry-After and has the
// main loop do the work; the client's retry then finds room.
static bool compact_pending;

static void compact_action(void) {
    compact_pending = false;
    if (op == OP_NONE) fs_compact();
}

static const http_response_t *put_begin(const char *url, uint32_t content_length) {
    if (!parse_name(url)) return &r400;
    if (op != OP_NONE) return &r503;
    switch (fs_write_room(content_length)) {
    case FS_ROOM_NONE:
        return &r507;
    case FS_ROOM_COMPACT:
        if (!compact_pending) {
            compact_pending = true;
            after(msec(50), compact_action);     // lets this answer go out first
        }
        return &r503_retry;
    case FS_ROOM_NOW:
        break;
    }
    if (!fs_write_begin(name, content_length)) return &r507;
    take(OP_UPLOAD);
    upload_failed = false;
    return NULL;
}

static void put_body(const uint8_t *data, uint16_t len) {
    if (!upload_failed && !fs_write_data(data, len)) upload_failed = true;
}

static const http_response_t *put_end(http_stream_read_fn *source) {
    (void)source;
    if (upload_failed || !fs_write_end()) {
        fs_write_abort();
        return &r500;
    }
    return &r201;
}

// ── DELETE ───────────────────────────────────────────────────────────────────

static const http_response_t *del_begin(const char *url, uint32_t content_length) {
    (void)content_length;
    if (!parse_name(url)) return &r400;
    if (op == OP_UPLOAD) return &r503;
    return fs_remove(name) ? &r204 : &r404;
}

// ── Registration ─────────────────────────────────────────────────────────────

const http_stream_route_t robot_files_routes[] = {
    { "GET",    "/fs",  get_begin, NULL,     get_end, finish },
    { "PUT",    "/fs/", put_begin, put_body, put_end, finish },
    { "DELETE", "/fs/", del_begin, NULL,     NULL,    NULL   },
};
const int robot_files_route_count = sizeof(robot_files_routes) / sizeof(robot_files_routes[0]);
