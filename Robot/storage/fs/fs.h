// Robot/storage/fs/fs.h — minimal named-file store on top of a raw
// byte-addressable erase/write/read flash device.
//
// Board-agnostic: talks to flash only through the fs_hw_t function
// pointers the board supplies via fs_bind_hw(). No vendor headers, no
// board knowledge — see Robot/CLAUDE.md.
//
// Not a general-purpose filesystem: a fixed-size directory (ping-ponged
// across two sectors for power-loss safety) plus an append-only data log
// over the remaining sectors, compacted on demand when the log fills up.
// Sized for a small volume (a handful of KB) holding a handful of small
// text files — see fs.c for the on-disk layout.

#ifndef ROBOT_STORAGE_FS_H
#define ROBOT_STORAGE_FS_H

#include <stdbool.h>
#include <stdint.h>

// Longest filename this store can hold, including the null terminator.
#define FS_NAME_MAX 16

// Board-supplied raw flash primitives, all covering the whole volume the
// board hands this store (see fs_bind_hw()). Sector size/count and the
// volume's base address are board/hardware facts — Robot/ doesn't assume
// any particular geometry, only that erases happen a whole sector at a
// time and writes/reads can start and end anywhere within a sector.
typedef struct {
    uint32_t sector_size;
    uint32_t sector_count;
    bool (*erase_sector)(uint32_t sector);
    bool (*write)(uint32_t offset, const uint8_t *data, uint32_t len);
    bool (*read)(uint32_t offset, uint8_t *data, uint32_t len);
} fs_hw_t;

// fs_bind_hw — board supplies its raw flash primitives, then this call
// mounts the volume (formatting it if it's blank or the directory is
// unreadable). Call once, before any other fs_* call.
void fs_bind_hw(const fs_hw_t *hw);

// fs_list — print "name  size" for every file in the volume.
void fs_list(void);

bool fs_remove(const char *name);
bool fs_rename(const char *old_name, const char *new_name);
bool fs_copy(const char *src_name, const char *dst_name);

// fs_append_line — append text plus a trailing newline to name, creating
// it if it doesn't exist.
bool fs_append_line(const char *name, const char *text);

// fs_run — stream name's contents through the CLI interpreter one byte at
// a time via keyIn(), as though it had been typed.
bool fs_run(const char *name);

// fs_read — copy up to max bytes of name, starting at offset, into buf.
// Returns the number of bytes copied, 0 at or past the end of the file, or
// -1 if the volume is not ready or the file does not exist. For callers that
// consume a file in pieces (e.g. a state machine that must not queue a whole
// file at once, unlike fs_run).
int fs_read(const char *name, uint32_t offset, uint8_t *buf, uint32_t max);

// fs_entry — name and size of the index'th file (0 .. count-1), for callers
// that list files themselves. False past the last one or if not mounted.
bool fs_entry(uint32_t index, char name[FS_NAME_MAX], uint32_t *size);

// fs_stats — files in use, maximum files, bytes of file data, total data
// bytes, and bytes free before a compaction would be needed. Any pointer may
// be NULL. False if not mounted.
bool fs_stats(uint32_t *files, uint32_t *max_files, uint32_t *used, uint32_t *total, uint32_t *free_now);

// Whole-file write from a stream of bytes, e.g. an upload that arrives in
// pieces. The data goes to the log tail as it comes; the directory changes
// once, at fs_write_end(), so the old file stays intact (and a power loss or
// a dropped connection loses only the new one). While a write is open every
// other change to the store is refused.
//   fs_write_begin  reserve `length` bytes for `name` (compacting if needed).
//                   False if the name is too long, the store is full or busy,
//                   or the volume is not mounted.
//   fs_write_data   append bytes; at most `length` in all. False on a flash error.
//   fs_write_end    commit: `name` now holds the bytes written (replacing any
//                   file of that name). Fails if fewer than `length` arrived.
//   fs_write_abort  discard an open write; harmless when none is open.
bool fs_write_begin(const char *name, uint32_t length);

// Whether fs_write_begin(name, length) would have to compact first, a slow
// flash erase that a caller with little stack or time (a network callback) may
// prefer to run from somewhere else:
//   FS_ROOM_NOW      it fits at the log tail; begin will not compact.
//   FS_ROOM_COMPACT  it fits only after fs_compact().
//   FS_ROOM_NONE     it will not fit even compacted (or the store is busy or
//                    not mounted); begin would fail.
// fs_compact repacks the log, reclaiming what deleted and replaced files left
// behind. False if the volume is not mounted, a streamed write is open, or
// a flash operation failed.
typedef enum { FS_ROOM_NOW, FS_ROOM_COMPACT, FS_ROOM_NONE } fs_room_t;
fs_room_t fs_write_room(uint32_t length);
bool fs_compact(void);
bool fs_write_data(const uint8_t *data, uint32_t len);
bool fs_write_end(void);
void fs_write_abort(void);

// fs_cat — print name's contents as raw text.
bool fs_cat(const char *name);

// fs_hexdump — print name's contents as an offset/hex/ASCII dump.
bool fs_hexdump(const char *name);

#endif // ROBOT_STORAGE_FS_H
