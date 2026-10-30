// Robot/net/web/web_slice.h — produce text a piece at a time, with no buffer for the whole.
//
// A stream route's source (http_stream_read_fn) is asked for "up to max bytes starting at
// offset". Rather than keep the whole response in RAM, regenerate it on every call and keep
// only the slice wanted: `skip` bytes are dropped, then up to `max` are stored. The cost is
// running the generator once per piece, which is nothing for responses of a few hundred
// bytes. `total` counts everything the generator wrote, kept or not, so a pass with max 0
// measures the response (for a Content-Length).

#ifndef WEB_SLICE_H
#define WEB_SLICE_H

#include <stdint.h>

typedef struct {
    uint8_t *out;
    uint16_t max, n;     // room, bytes stored
    uint32_t skip;       // bytes still to drop from the front
    uint32_t total;      // bytes generated, kept or not
} slice_t;

static inline void slice_init(slice_t *s, uint8_t *out, uint16_t max, uint32_t skip) {
    s->out = out; s->max = max; s->n = 0; s->skip = skip; s->total = 0;
}

static inline void slice_ch(slice_t *s, char c) {
    s->total++;
    if (s->skip) { s->skip--; return; }
    if (s->n < s->max) s->out[s->n++] = (uint8_t)c;
}

static inline void slice_str(slice_t *s, const char *t) { while (*t) slice_ch(s, *t++); }

static inline void slice_num(slice_t *s, uint32_t v) {
    char tmp[11]; int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) slice_ch(s, tmp[--n]);
}

static inline void slice_int(slice_t *s, int v) {
    if (v < 0) { slice_ch(s, '-'); slice_num(s, 0u - (uint32_t)v); }
    else       slice_num(s, (uint32_t)v);
}

// A JSON string: names are user data, so escape them.
static inline void slice_json(slice_t *s, const char *t) {
    slice_ch(s, '"');
    for (; *t; t++) {
        unsigned char c = (unsigned char)*t;
        if (c == '"' || c == '\\') { slice_ch(s, '\\'); slice_ch(s, (char)c); }
        else if (c >= 32 && c < 127) slice_ch(s, (char)c);
        else slice_ch(s, '?');
    }
    slice_ch(s, '"');
}

#endif // WEB_SLICE_H
