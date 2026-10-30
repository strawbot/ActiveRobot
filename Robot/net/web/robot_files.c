// Robot/net/web/robot_files.c — see robot_files.h.

#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "robot_files.h"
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

// ── One transfer at a time ───────────────────────────────────────────────────

typedef enum { OP_NONE, OP_LIST, OP_DOWNLOAD, OP_UPLOAD } op_t;

static op_t    op;
static char    name[FS_NAME_MAX];     // the file being downloaded or uploaded
static bool    upload_failed;         // a flash write failed part way
static char    header[200];           // a download's response header
static http_response_t header_resp;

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
// The listing is regenerated for every piece the engine asks for and sliced to
// the bytes wanted: no buffer for the whole thing, and the cost is nothing at
// 32 files.

typedef struct { uint8_t *out; uint16_t max, n; uint32_t skip; } slice_t;

static void put_ch(slice_t *s, char c) {
    if (s->skip) { s->skip--; return; }
    if (s->n < s->max) s->out[s->n++] = (uint8_t)c;
}
static void put_str(slice_t *s, const char *t) { while (*t) put_ch(s, *t++); }
static void put_num(slice_t *s, uint32_t v) {
    char tmp[11]; int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) put_ch(s, tmp[--n]);
}
static void put_json(slice_t *s, const char *t) {     // names are user data: escape them
    put_ch(s, '"');
    for (; *t; t++) {
        unsigned char c = (unsigned char)*t;
        if (c == '"' || c == '\\') { put_ch(s, '\\'); put_ch(s, (char)c); }
        else if (c >= 32 && c < 127) put_ch(s, (char)c);
        else put_ch(s, '?');
    }
    put_ch(s, '"');
}

static int list_read(uint32_t offset, uint8_t *buf, uint16_t max) {
    slice_t s = { buf, max, 0, offset };
    uint32_t files, maxf, used, total, freen;
    if (!fs_stats(&files, &maxf, &used, &total, &freen)) return -1;

    put_str(&s, "{\"files\":[");
    char n[FS_NAME_MAX]; uint32_t size;
    for (uint32_t i = 0; fs_entry(i, n, &size); i++) {
        if (i) put_ch(&s, ',');
        put_str(&s, "{\"name\":"); put_json(&s, n);
        put_str(&s, ",\"size\":"); put_num(&s, size);
        put_ch(&s, '}');
    }
    put_str(&s, "],\"used\":");  put_num(&s, used);
    put_str(&s, ",\"total\":");  put_num(&s, total);
    put_str(&s, ",\"free\":");   put_num(&s, total - used);
    put_str(&s, ",\"max\":");    put_num(&s, maxf);
    put_ch(&s, '}');
    return s.n;
}

static int file_read(uint32_t offset, uint8_t *buf, uint16_t max) {
    return fs_read(name, offset, buf, max);       // 0 at the end, -1 on an error
}

// ── GET ──────────────────────────────────────────────────────────────────────

static const http_response_t *get_begin(const char *url, uint32_t content_length) {
    (void)content_length;
    if (strcmp(url, "/fs") == 0) return take(OP_LIST) ? NULL : &r503;

    if (!is_file_url(url) || !parse_name(url)) return &r400;
    uint32_t size;
    if (!file_size(name, &size)) return &r404;
    return take(OP_DOWNLOAD) ? NULL : &r503;
}

static const char list_header_text[] =
    "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
static const http_response_t list_header = { list_header_text, sizeof(list_header_text) - 1 };

static char *add(char *p, const char *t) { while (*t) *p++ = *t++; return p; }

static const http_response_t *get_end(http_stream_read_fn *source) {
    if (op == OP_LIST) {
        *source = list_read;
        return &list_header;
    }
    uint32_t size = 0;
    file_size(name, &size);
    char *p = add(header, "HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: ");
    char digits[11]; int n = 0;
    do { digits[n++] = (char)('0' + size % 10); size /= 10; } while (size);
    while (n) *p++ = digits[--n];
    p = add(p, "\r\nContent-Disposition: attachment; filename=\"");
    p = add(p, name);
    p = add(p, "\"\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n");
    header_resp.data   = header;
    header_resp.length = (uint32_t)(p - header);
    *source = file_read;
    return &header_resp;
}

// ── PUT ──────────────────────────────────────────────────────────────────────

static const http_response_t *put_begin(const char *url, uint32_t content_length) {
    if (!parse_name(url)) return &r400;
    if (op != OP_NONE) return &r503;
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
