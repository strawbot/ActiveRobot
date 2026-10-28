// Robot/storage/calib/calib.c — see calib.h.

#include "calib.h"
#include "fs.h"
#include "printers.h"
#include "cli.h"
#include "tea.h"
#include "byteq.h"
#include <string.h>

#define CALIB_TMP "calib.tmp"

static struct { const char *word; int32_t (*get)(void); } items[CALIB_MAX];
static uint8_t count;

bool calib_register(const char *word, int32_t (*get)(void)) {
    if (count >= CALIB_MAX) return false;
    items[count].word = word;
    items[count].get  = get;
    count++;
    return true;
}

// Decimal text for v, into the end of buf; returns the start.
static char *dec(char *end, int32_t v) {
    uint32_t u = v < 0 ? 0U - (uint32_t)v : (uint32_t)v;
    char *p = end;
    *--p = 0;
    do { *--p = (char)('0' + u % 10U); u /= 10U; } while (u);
    if (v < 0) *--p = '-';
    return p;
}

static void (*writers[CALIB_MAX_WRITERS])(calib_line_fn);
static uint8_t nwriters;
static uint16_t lines_saved;
static bool     save_failed;

bool calib_register_writer(void (*writer)(calib_line_fn emit)) {
    if (nwriters >= CALIB_MAX_WRITERS) return false;
    writers[nwriters++] = writer;
    return true;
}

// ── saving: staged in RAM, written to flash one line per scheduler pass ────
//
// calib_save() used to write every line straight to fs_append_line() in one
// call. Each append is its own directory-sector erase+rewrite (see fs.c's
// own header comment), so a save with two dozen calibrated wires did two
// dozen sector erases back to back inside one action — exactly the
// "callbacks return quickly, long work goes on later()" rule (Robot/
// CLAUDE.md) this module itself was violating, worst of all from wirecal's
// automatic save on every completed run. Getters and writers are still
// called synchronously up front (cheap: RAM only, no flash access) into a
// staging buffer; calib_save_step() then drains one entry per pass, so the
// flash-erase cost is spread across N scheduler passes instead of piled
// into one.
#define CALIB_MAX_PENDING 48U
typedef struct { const char *word; int32_t v[8]; uint8_t n; } calib_pending_t;
static calib_pending_t pending[CALIB_MAX_PENDING];
static uint8_t pending_n;
static uint8_t save_step_i;
static void (*save_done)(bool ok);
static bool save_named;

static void calib_save_step(void);

// Stages "<values...> <word>" instead of writing it. Matches calib_line_fn.
static bool stage_line(const char *word, const int32_t *v, uint8_t n) {
    if (pending_n >= CALIB_MAX_PENDING) return false;
    calib_pending_t *p = &pending[pending_n];
    p->word = word;
    if (n > 8U) n = 8U;
    for (uint8_t i = 0; i < n; i++) p->v[i] = v[i];
    p->n = n;
    pending_n++;
    return true;
}

// Render one staged entry and append it. Sticky failure flag, same as before.
static bool write_pending(const calib_pending_t *p) {
    if (save_failed) return false;
    char line[8 * 12 + 24 + 1];
    line[0] = 0;
    for (uint8_t i = 0; i < p->n; i++) {
        char num[16];
        strcat(line, dec(num + sizeof num, p->v[i]));
        strcat(line, " ");
    }
    strncat(line, p->word, 24);
    if (!fs_append_line(CALIB_TMP, line)) { save_failed = true; return false; }
    lines_saved++;
    return true;
}

static void calib_save_step(void) {
    if (save_step_i >= pending_n) {
        bool ok = !save_failed;
        if (save_failed) {
            fs_remove(CALIB_TMP);
            print("calib: save failed (fs not mounted or full)"); printCr();
        } else if (!lines_saved) {
            fs_remove(CALIB_FILE);
        } else if (!fs_rename(CALIB_TMP, CALIB_FILE)) {
            print("calib: save failed (rename)"); printCr();
            ok = false;
        }
        if (save_done) save_done(ok);
        return;
    }
    write_pending(&pending[save_step_i++]);
    later(calib_save_step);
}

// calib_save — stage every registered value and writer line, then write
// them to flash one per scheduler pass. Returns immediately; done(ok), if
// given, is called once the file is fully written (or the save failed).
void calib_save(void (*done)(bool ok)) {
    if (!save_named) { save_named = true; namedAction(calib_save_step); }
    save_done = done;
    pending_n = 0;
    for (uint8_t i = 0; i < count; i++) {
        int32_t v = items[i].get();
        stage_line(items[i].word, &v, 1);
    }
    for (uint8_t i = 0; i < nwriters; i++) writers[i](stage_line);

    fs_remove(CALIB_TMP);   // a stale temp from an interrupted save
    lines_saved = 0;
    save_failed = false;
    save_step_i = 0;
    later(calib_save_step);
}

// Loading is a small state machine on the TEA scheduler. The CLI reads keys
// asynchronously (keyIn() only queues; the cli() action parses later), so the
// loader feeds ONE line, then waits until the CLI is idle and its key queue is
// empty before feeding the next. That bounds the queue use to one line whatever
// the file length, and each wait is a short in() so other actions keep running.
// Key echo is off for the duration, and no_prompt() before each line silences
// that line's prompt (the CLI resets it after every line).

#define LINE_MAX_BYTES 64
#define LOAD_POLL_MS   1

static uint32_t load_off;
static bool     loading;
static bool     saved_echo;

static void calib_step(void);

static void calib_done(void) {
    loading = false;
    if (saved_echo) autoEchoOn();
}

static void calib_step(void) {
    if (!cli_is_off() || qbq(keyq)) {   // previous line still being interpreted
        in(msec(LOAD_POLL_MS), calib_step);
        return;
    }
    uint8_t buf[LINE_MAX_BYTES];
    int n = fs_read(CALIB_FILE, load_off, buf, sizeof buf);
    if (n <= 0) { calib_done(); return; }   // end of file, or no file at all

    int len = 0;                            // through the newline, else the whole read
    while (len < n && buf[len++] != '\n') { }
    no_prompt();                            // no prompt for this line
    for (int i = 0; i < len; i++) keyIn(buf[i]);
    load_off += (uint32_t)len;
    in(msec(LOAD_POLL_MS), calib_step);
}

static void calib_startup(void) {
    if (loading) return;
    loading = true;
    load_off = 0;
    saved_echo = autoEchoIs();
    autoEchoOff();
    calib_step();
}

void calib_load(void) {
    static bool named;
    if (!named) { named = true; namedAction(calib_startup); namedAction(calib_step); }
    later(calib_startup);
}

static void calib_cli_save_done(bool ok) {
    if (ok) { print("calib: saved "); printDec0(lines_saved); print(" value(s)"); printCr(); }
}

void calib_cli_save(void) {
    calib_save(calib_cli_save_done);
}
