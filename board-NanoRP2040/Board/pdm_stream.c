// pdm_stream.c -- continuous mic -> host audio stream (CLI words mic-stream,
// mic-stream-stop). Replaces "record clips to flash, then YMODEM them off":
// flash writes park Core0 and punch holes in the PDM stream, and the pull was
// slow. 8 kHz x 16 bit is only 16 KB/s, a small slice of a USB full-speed pipe.
//
// Frames ride the same CDC port as the CLI (no second USB interface). Each
// is written to the TinyUSB TX FIFO whole, from the same cooperative action
// context that drains the CLI's emitq, so a frame is never split by text:
//
//   0xA5 0x5A | seq u16 | 128 x int16 sample | sum u16        (all little-endian)
//
// A recognition window's int8 spectrogram follows as row frames, a few rows
// after each audio frame:
//
//   0xA5 0x5C | win_seq u16 | row u8 | 20 x int8 | sum u16
//
// win_seq is the audio seq current when the window completed.
//
// sum = (seq + every sample, taken as uint16) mod 65536. seq counts frames
// *produced*, including ones dropped because the FIFO was full, so the host
// sees a gap as a seq jump. CLI text (prompt, "voice: heard") may sit between
// frames; the host resyncs on the 0xA5 0x5A marker and checks sum.
//
// The stream stops on mic-stream-stop, or by itself when the host closes the
// port. The board reboots whenever the port is opened, so it never starts on.

#include <stdint.h>
#include <stdbool.h>

#include "tusb.h"
#include "printers.h"
#include "cli.h"

#include "pdm_mic.h"
#include "pdm_stream.h"

#define STREAM_FRAME_SAMPLES 128                       // 16 ms at 8 kHz, = one voice hop
#define STREAM_FRAME_BYTES   (2 + 2 + STREAM_FRAME_SAMPLES * 2 + 2)

#define SPEC_ROWS_MAX 64
#define SPEC_COLS 20
#define SPEC_ROW_BYTES (2 + 2 + 1 + SPEC_COLS + 2)
#define SPEC_ROWS_PER_FRAME 5   // 5 x 27 B after each 262 B audio frame fits the 1024 B TX FIFO

static int8_t g_spec[SPEC_ROWS_MAX][SPEC_COLS];
static int g_spec_rows = 0;      // rows in the window being sent
static int g_spec_next = 0;      // next row to send; == g_spec_rows when idle
static uint16_t g_spec_seq;

static bool g_streaming = false;
static uint16_t g_seq = 0;
static int g_fill = 0;
static int16_t g_buf[STREAM_FRAME_SAMPLES];

static void send_spec_rows(void);

static void send_frame(void) {
    uint8_t f[STREAM_FRAME_BYTES];
    uint16_t sum = g_seq;
    f[0] = 0xA5; f[1] = 0x5A;
    f[2] = (uint8_t)g_seq; f[3] = (uint8_t)(g_seq >> 8);
    for (int i = 0; i < STREAM_FRAME_SAMPLES; i++) {
        uint16_t s = (uint16_t)g_buf[i];
        f[4 + 2 * i] = (uint8_t)s; f[5 + 2 * i] = (uint8_t)(s >> 8);
        sum = (uint16_t)(sum + s);
    }
    f[STREAM_FRAME_BYTES - 2] = (uint8_t)sum; f[STREAM_FRAME_BYTES - 1] = (uint8_t)(sum >> 8);
    g_seq++;
    // Whole frame or nothing: a partial frame would desync the host. A dropped
    // frame shows up there as a seq gap.
    if (tud_cdc_write_available() >= STREAM_FRAME_BYTES) {
        tud_cdc_write(f, STREAM_FRAME_BYTES);
        tud_cdc_write_flush();
    }
    send_spec_rows();
}

void pdm_stream_offer_spec(const int8_t *spec, int rows, int cols) {
    if (!g_streaming || g_spec_next < g_spec_rows) return;       // off, or still sending the last one
    if (rows > SPEC_ROWS_MAX || cols != SPEC_COLS) return;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) g_spec[r][c] = spec[r * cols + c];
    g_spec_rows = rows; g_spec_next = 0; g_spec_seq = g_seq;
}

static void send_spec_rows(void) {
    for (int n = 0; n < SPEC_ROWS_PER_FRAME && g_spec_next < g_spec_rows; n++) {
        if (tud_cdc_write_available() < SPEC_ROW_BYTES) return;
        uint8_t f[SPEC_ROW_BYTES];
        uint16_t sum = g_spec_seq + (uint16_t)g_spec_next;
        f[0] = 0xA5; f[1] = 0x5C;
        f[2] = (uint8_t)g_spec_seq; f[3] = (uint8_t)(g_spec_seq >> 8);
        f[4] = (uint8_t)g_spec_next;
        for (int c = 0; c < SPEC_COLS; c++) { f[5 + c] = (uint8_t)g_spec[g_spec_next][c]; sum = (uint16_t)(sum + (uint8_t)g_spec[g_spec_next][c]); }
        f[SPEC_ROW_BYTES - 2] = (uint8_t)sum; f[SPEC_ROW_BYTES - 1] = (uint8_t)(sum >> 8);
        tud_cdc_write(f, SPEC_ROW_BYTES);
        g_spec_next++;
    }
    tud_cdc_write_flush();
}

void pdm_stream_feed_sample(int16_t sample) {
    if (!g_streaming) return;
    if (!tud_cdc_connected()) { g_streaming = false; return; }
    g_buf[g_fill++] = sample;
    if (g_fill < STREAM_FRAME_SAMPLES) return;
    g_fill = 0;
    send_frame();
}

void mic_stream_cli(void) {
    pdm_mic_init(); // ensure the capture pipeline this feeds off is running
    g_fill = 0;
    g_seq = 0;
    g_spec_rows = g_spec_next = 0;
    g_streaming = true;
}

void mic_stream_stop_cli(void) {
    g_streaming = false;
    print("mic-stream: stopped");
    printCr();
}
