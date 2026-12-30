#pragma once

#include <stddef.h>
#include <stdint.h>

#define SECTOR_SIZE 512

struct blkdev {
    const char *name;
    uint64_t sectors;
    int (*read)(struct blkdev *dev, uint64_t lba, uint32_t count, void *buf);
    int (*write)(struct blkdev *dev, uint64_t lba, uint32_t count,
                 const void *buf);
    // Optional: what the device keeps in a write cache of its own, out to the
    // medium.
    int (*flush)(struct blkdev *dev);
    void *priv;
    struct blkdev *parent_disk; // a partition's disk; null for a disk
};

void blk_register(struct blkdev *dev);
void blk_scan_partitions(); // each disk's GPT, its partitions registered
// its place, as blk_get_device takes it; -1 if none
int blk_get_index(const struct blkdev *dev);
void blk_invalidate(struct blkdev *dev); // the cache's copies of it gone

struct file;
// /dev/vda's file
int blk_open(struct blkdev *dev, int flags, struct file **out);
struct blkdev *blk_find_device(const char *name);
struct blkdev *blk_get_device(uint64_t index); // null past the last device

// A block of a disk, as the block cache has it. In Unix's own words: buf_read
// is bread, buf_release is brelse, and buf_mark_dirty is what bdwrite does.
struct buf {
    struct blkdev *dev;
    uint64_t block;
    size_t size;
    uint8_t *data;
    int refs;                  // how many use it now
    struct buf *hash_next;     // in its bucket
    struct buf *newer, *older; // in the list by last use
    bool reading;              // coming from the disk: its data not there yet
    int error;                 // why that read failed
    bool dirty;                // changed since it was last written
    uint64_t dirty_since;      // when it went from clean to dirty
    // in the dirty list, the oldest change first
    struct buf *dirty_next, *dirty_prev;
};

// The buffer of a block, read from the disk if it is not in the cache; in use
// until released.
int buf_read(struct blkdev *dev, uint64_t block, size_t size, struct buf **out);
// The same for a block about to be overwritten whole: not read, zeroed if new.
int buf_get(struct blkdev *dev, uint64_t block, size_t size, struct buf **out);
void buf_release(struct buf *buf);

// Marks it changed: written back later, by the flusher, sync, fsync or
// eviction.
void buf_mark_dirty(struct buf *buf);
// The block is no longer what it was (freed): its buffer, changed or not, goes
// unwritten.
void buf_forget(struct blkdev *dev, uint64_t block, size_t size);

int blk_sync(); // every changed buffer out now, and on the medium
void blk_start_flusher();
size_t blk_get_cache_size(); // the bytes the block cache holds
