// Host test for fs.c's streamed write (fs_write_*):
//   cc -Wall -Itest/stub -I. test/fs_write_test.c fs.c -o fs_write_test && ./fs_write_test
// Same fake flash as fs_test.c: a byte can only be written where it is erased.

#include "fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTORS 8
#define SECTOR  1024

static uint8_t flash[SECTORS * SECTOR];
static int violations, fails;

static bool hw_erase(uint32_t s) { if (s >= SECTORS) return false; memset(flash + s * SECTOR, 0xFF, SECTOR); return true; }
static bool hw_write(uint32_t off, const uint8_t *d, uint32_t n) {
    if (off + n > sizeof flash) return false;
    for (uint32_t i = 0; i < n; i++) {
        if (flash[off + i] != 0xFF) { violations++; return false; }
        flash[off + i] = d[i];
    }
    return true;
}
static bool hw_read(uint32_t off, uint8_t *d, uint32_t n) {
    if (off + n > sizeof flash) return false;
    memcpy(d, flash + off, n); return true;
}
static const fs_hw_t hw = { SECTOR, SECTORS, hw_erase, hw_write, hw_read };

void keyIn(uint8_t c) { (void)c; }
void print(const char *s) { (void)s; }
void printCr(void) {}
void printDec(unsigned int n) { (void)n; }
void printChar(unsigned char c) { (void)c; }
void printHex2(unsigned int n) { (void)n; }
void printHex4(unsigned int n) { (void)n; }
void printHex(unsigned int n) { (void)n; }
void printnHex(unsigned int n, unsigned int h) { (void)n; (void)h; }

#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint8_t pattern[4000];

static bool put(const char *name, const uint8_t *d, uint32_t n, uint32_t chunk) {
    if (!fs_write_begin(name, n)) return false;
    for (uint32_t i = 0; i < n; i += chunk) {
        uint32_t k = n - i < chunk ? n - i : chunk;
        if (!fs_write_data(d + i, k)) { fs_write_abort(); return false; }
    }
    return fs_write_end();
}

static bool same(const char *name, const uint8_t *d, uint32_t n) {
    uint8_t buf[4096];
    int got = fs_read(name, 0, buf, sizeof buf);
    return got == (int)n && memcmp(buf, d, n) == 0;
}

int main(void) {
    for (unsigned i = 0; i < sizeof pattern; i++) pattern[i] = (uint8_t)(i * 7 + 3);
    hw_erase(0);
    for (int s = 0; s < SECTORS; s++) hw_erase((uint32_t)s);
    fs_bind_hw(&hw);

    // new file, odd chunk size, binary content including 0x00 and 0xFF
    pattern[10] = 0x00; pattern[11] = 0xFF;
    CHECK(put("bin", pattern, 1500, 536));
    CHECK(same("bin", pattern, 1500));

    // zero-length file
    CHECK(put("empty", pattern, 0, 100));
    CHECK(same("empty", pattern, 0));

    // replace keeps the new content, old file's name unique
    CHECK(put("bin", pattern + 5, 700, 100));
    CHECK(same("bin", pattern + 5, 700));
    uint32_t files; CHECK(fs_stats(&files, NULL, NULL, NULL, NULL) && files == 2);

    // abort leaves the old file alone, and later writes still work (tail skipped)
    CHECK(fs_write_begin("bin", 900));
    CHECK(fs_write_data(pattern, 300));
    fs_write_abort();
    CHECK(same("bin", pattern + 5, 700));
    CHECK(fs_append_line("log", "hello"));
    CHECK(put("after", pattern + 9, 400, 128));
    CHECK(same("after", pattern + 9, 400));
    CHECK(same("bin", pattern + 5, 700));

    // while a write is open everything else is refused
    CHECK(fs_write_begin("x", 100));
    CHECK(!fs_write_begin("y", 10));
    CHECK(!fs_append_line("log", "no"));
    CHECK(!fs_remove("after"));
    CHECK(!fs_rename("after", "z"));
    CHECK(!fs_copy("after", "z"));
    CHECK(!fs_write_data(pattern, 101));        // more than reserved
    CHECK(fs_write_data(pattern, 100));
    CHECK(fs_write_end());
    CHECK(same("x", pattern, 100));

    // short write does not commit
    CHECK(fs_write_begin("short", 200));
    CHECK(fs_write_data(pattern, 150));
    CHECK(!fs_write_end());
    char name[FS_NAME_MAX]; uint32_t size; bool seen = false;
    for (uint32_t i = 0; fs_entry(i, name, &size); i++) if (!strcmp(name, "short")) seen = true;
    CHECK(!seen);

    // too-long name, too big for the volume
    CHECK(!fs_write_begin("this-name-is-way-too-long", 10));
    CHECK(!fs_write_begin("huge", 100000));

    // fills the volume, then compaction makes room once files are deleted
    CHECK(fs_remove("bin") && fs_remove("after") && fs_remove("x") && fs_remove("empty"));
    CHECK(put("big1", pattern, 3000, 536));
    CHECK(put("big2", pattern, 3000, 536));
    CHECK(!put("big3", pattern, 3000, 536));    // would not fit even compacted
    CHECK(fs_remove("big1"));
    CHECK(put("big3", pattern + 1, 3000, 536));  // needs compaction of big1's space
    CHECK(same("big3", pattern + 1, 3000));
    CHECK(same("big2", pattern, 3000));

    // fs_write_room tells the three cases apart without compacting
    CHECK(fs_write_room(100) == FS_ROOM_NOW);           // big3 + big2 left a little at the tail
    CHECK(fs_write_room(1000) == FS_ROOM_NONE);         // 6000 live, 144 left, and nothing to reclaim
    CHECK(fs_write_room(6000) == FS_ROOM_NONE);         // never
    CHECK(fs_write_room(100000) == FS_ROOM_NONE);
    CHECK(fs_remove("big2"));
    CHECK(fs_write_room(3000) == FS_ROOM_COMPACT);      // tail is full, big3 and "log" (3007 B) are live
    CHECK(fs_write_room(3138) == FS_ROOM_NONE);         // 3007 live + 3138 > 6144 region
    CHECK(fs_write_room(3137) == FS_ROOM_COMPACT);
    CHECK(fs_compact());
    CHECK(fs_write_room(3137) == FS_ROOM_NOW);
    CHECK(same("big3", pattern + 1, 3000));
    CHECK(fs_write_begin("busy", 10));
    CHECK(fs_write_room(1) == FS_ROOM_NONE && !fs_compact());   // a write is open
    fs_write_abort();
    CHECK(fs_copy("big3", "twin"));                     // shared bytes count once
    CHECK(fs_write_room(3137) == FS_ROOM_NOW);
    CHECK(fs_remove("twin"));
    CHECK(put("big2", pattern, 3000, 536));
    CHECK(same("big2", pattern, 3000));

    // survives a remount
    fs_bind_hw(&hw);
    CHECK(same("big3", pattern + 1, 3000));
    CHECK(same("big2", pattern, 3000));

    // fs_stats / fs_entry agree
    uint32_t used, total, freen, maxf;
    CHECK(fs_stats(&files, &maxf, &used, &total, &freen));
    uint32_t sum = 0; uint32_t n = 0;
    for (uint32_t i = 0; fs_entry(i, name, &size); i++) { sum += size; n++; }
    CHECK(n == files && sum == used && maxf == 32 && total == 6144);

    CHECK(violations == 0);
    printf(fails ? "FAILED: %d\n" : "fs_write_test: all passed\n", fails);
    return fails != 0;
}
