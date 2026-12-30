#include <stddef.h>
#include <stdint.h>

#include <blk.h>
#include <errno.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memcmp.h>
#include <memcpy.h>
#include <memset.h>
#include <mutex.h>
#include <printf.h>
#include <sched.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>
#include <vfs.h>

#include "../mm/pmm.h"
#include "pmap.h"

#define MAX_DEVICES 32

static struct blkdev *devices[MAX_DEVICES];
static int device_count;

void blk_register(struct blkdev *dev) {
    if (device_count < MAX_DEVICES) {
        devices[device_count++] = dev;
    }
}

struct blkdev *blk_get_device(uint64_t index) {
    return index < (uint64_t)device_count ? devices[index] : nullptr;
}

struct blkdev *blk_find_device(const char *name) {
    for (int i = 0; i < device_count; i++) {
        const char *known = devices[i]->name, *wanted = name;
        while (*known && *known == *wanted) {
            known++, wanted++;
        }
        if (*known == *wanted) {
            return devices[i];
        }
    }
    return nullptr;
}

// GPT: each partition a device of its own, named for the disk and its number,
// as vda3.
struct partition {
    struct blkdev dev;
    struct blkdev *disk;
    uint64_t first_lba;
    char name[16];
};

static int partition_read(struct blkdev *dev, uint64_t lba, uint32_t count,
                          void *buf) {
    struct partition *partition = dev->priv;
    struct blkdev *disk = partition->disk;
    return lba + count > dev->sectors
               ? -EIO
               : disk->read(disk, partition->first_lba + lba, count, buf);
}

static int partition_write(struct blkdev *dev, uint64_t lba, uint32_t count,
                           const void *buf) {
    struct partition *partition = dev->priv;
    struct blkdev *disk = partition->disk;
    return lba + count > dev->sectors
               ? -EIO
               : disk->write(disk, partition->first_lba + lba, count, buf);
}

#define GPT_SIGNATURE   0x5452415020494645ULL // "EFI PART"
#define MAX_GPT_ENTRIES 256

struct gpt_header {
    uint64_t signature;
    uint32_t revision, header_size, header_crc, reserved;
    uint64_t my_lba, alternate_lba, first_usable_lba, last_usable_lba;
    uint8_t disk_guid[16];
    uint64_t entries_lba;
    uint32_t entry_count, entry_size, entries_crc;
};

struct gpt_entry {
    uint8_t type_guid[16]; // all zero: not in use
    uint8_t unique_guid[16];
    uint64_t first_lba, last_lba, attributes;
    uint16_t name[36];
};

static bool is_header_ok(const struct gpt_header *header) {
    return header->signature == GPT_SIGNATURE &&
           header->entry_size >= sizeof(struct gpt_entry) &&
           SECTOR_SIZE % header->entry_size == 0 &&
           header->entry_count <= MAX_GPT_ENTRIES;
}

static bool is_entry_used(const struct gpt_entry *entry,
                          const struct blkdev *disk) {
    bool has_type = false;
    for (int i = 0; i < 16; i++) {
        has_type |= entry->type_guid[i] != 0;
    }
    return has_type && entry->first_lba <= entry->last_lba &&
           entry->last_lba < disk->sectors;
}

// The disk's name, then the number: at most three digits.
static void name_partition(struct partition *partition, unsigned number) {
    unsigned len = 0;
    for (const char *c = partition->disk->name;
         *c && len < sizeof partition->name - 4; c++) {
        partition->name[len++] = *c;
    }
    if (number >= 100) {
        partition->name[len++] = '0' + number / 100;
    }
    if (number >= 10) {
        partition->name[len++] = '0' + number / 10 % 10;
    }
    partition->name[len++] = '0' + number % 10;
    partition->name[len] = 0;
}

static bool add_partition(struct blkdev *disk, unsigned number,
                          const struct gpt_entry *entry) {
    struct partition *partition = kmalloc(sizeof(*partition));
    if (!partition) {
        return false;
    }
    *partition =
        (struct partition){.disk = disk, .first_lba = entry->first_lba};
    name_partition(partition, number);
    partition->dev =
        (struct blkdev){.name = partition->name,
                        .sectors = entry->last_lba - entry->first_lba + 1,
                        .read = partition_read,
                        .write = partition_write,
                        .priv = partition,
                        .parent_disk = disk};
    blk_register(&partition->dev);
    return true;
}

// Registers each used entry of the disk's table; how many. sector is room to
// read into.
static int scan_gpt_with(struct blkdev *disk, uint8_t *sector) {
    // Read the header
    if (disk->read(disk, 1, 1, sector) != 0) {
        return 0;
    }
    struct gpt_header header;
    memcpy(&header, sector, sizeof header); // sector is read over below
    if (!is_header_ok(&header)) {
        return 0;
    }

    // Go through the table, a sector of entries at a time
    int found_count = 0;
    uint32_t entries_per_sector = SECTOR_SIZE / header.entry_size;
    for (uint32_t i = 0; i < header.entry_count && device_count < MAX_DEVICES;
         i++) {
        uint32_t index = i % entries_per_sector;
        if (index == 0 &&
            disk->read(disk, header.entries_lba + i / entries_per_sector, 1,
                       sector) != 0) {
            break;
        }
        const struct gpt_entry *entry =
            (const struct gpt_entry *)(sector + index * header.entry_size);
        if (!is_entry_used(entry, disk)) {
            continue;
        }
        if (!add_partition(disk, i + 1, entry)) {
            break;
        }
        found_count++;
    }
    return found_count;
}

static void scan_gpt(struct blkdev *disk) {
    uint8_t *sector = kmalloc(SECTOR_SIZE);
    if (!sector) {
        return;
    }
    int found_count = scan_gpt_with(disk, sector);
    if (found_count) {
        printf("blk: %s: %d GPT partitions found\n", disk->name, found_count);
    }
    kfree(sector);
}

// The disk's partitions read again, as BLKRRPART asks: none of them may be
// mounted. The old ones stay allocated, for files still open on them, but are
// no longer found.
int blk_rescan(struct blkdev *disk) {
    // Refuse a partition, and a disk with one mounted
    if (disk->parent_disk) {
        return -EINVAL;
    }
    for (int i = 0; i < device_count; i++) {
        if (devices[i]->parent_disk == disk && vfs_is_blk_mounted(devices[i])) {
            return -EBUSY;
        }
    }

    // Take its partitions off the list, the rest moving up
    int kept_count = 0;
    for (int i = 0; i < device_count; i++) {
        if (devices[i]->parent_disk != disk) {
            devices[kept_count++] = devices[i];
        }
    }
    device_count = kept_count;

    // Read the table as the disk has it now
    blk_invalidate(disk);
    scan_gpt(disk);
    return 0;
}

void blk_scan_partitions() {
    int disk_count = device_count; // the partitions found are added after these
    for (int i = 0; i < disk_count; i++) {
        if (!devices[i]->parent_disk) {
            scan_gpt(devices[i]);
        }
    }
}

// The block cache: a hash table for finding, a list from newest to oldest for
// choosing what goes. It grows to a quarter of memory, but not while free pages
// run short.
#define BUCKET_COUNT 4096

static struct mutex cache_lock; // all-zero is an unlocked mutex
static struct buf *buckets[BUCKET_COUNT];
static struct buf *newest, *oldest;
static size_t buf_count, cache_size, dirty_count; // the size in bytes
// the changed ones, in the order they were
static struct buf *dirty_newest, *dirty_oldest;
static struct mutex sync_lock; // one writer of them at a time
// a read is done: whoever waits for it looks again
static struct cond read_done;

size_t blk_get_cache_size() { return cache_size; }

static struct buf **get_bucket(struct blkdev *dev, uint64_t block) {
    uint64_t hash = block * 0x9e3779b97f4a7c15ull ^ (uintptr_t)dev;
    return &buckets[(hash >> 40) % BUCKET_COUNT];
}

static void lru_remove(struct buf *buf) {
    *(buf->newer ? &buf->newer->older : &newest) = buf->older;
    *(buf->older ? &buf->older->newer : &oldest) = buf->newer;
}

static void lru_add(struct buf *buf) {
    buf->newer = nullptr;
    buf->older = newest;
    *(newest ? &newest->newer : &oldest) = buf;
    newest = buf;
}

static void bucket_remove(struct buf *buf) {
    struct buf **link = get_bucket(buf->dev, buf->block);
    while (*link != buf) {
        link = &(*link)->hash_next;
    }
    *link = buf->hash_next;
}

// Into the hash table and the list, as the newest; and out of both. Under
// cache_lock.
static void add_to_cache(struct buf *buf) {
    struct buf **bucket = get_bucket(buf->dev, buf->block);
    buf->hash_next = *bucket;
    *bucket = buf;
    lru_add(buf);
    buf_count++;
    cache_size += buf->size;
}

static void remove_from_cache(struct buf *buf) {
    lru_remove(buf);
    bucket_remove(buf);
    buf_count--;
    cache_size -= buf->size;
}

static struct buf *find_buf(struct blkdev *dev, uint64_t block, size_t size) {
    for (struct buf *buf = *get_bucket(dev, block); buf; buf = buf->hash_next) {
        if (buf->dev == dev && buf->block == block && buf->size == size) {
            return buf;
        }
    }
    return nullptr;
}

// Under cache_lock: changed now, at the end of the dirty list if it was clean.
static void mark_dirty(struct buf *buf) {
    if (buf->dirty) {
        return;
    }
    buf->dirty = true;
    buf->dirty_since = time_get_mono();
    buf->dirty_next = nullptr;
    buf->dirty_prev = dirty_newest;
    *(dirty_newest ? &dirty_newest->dirty_next : &dirty_oldest) = buf;
    dirty_newest = buf;
    dirty_count++;
}

static void mark_clean(struct buf *buf) {
    if (!buf->dirty) {
        return;
    }
    buf->dirty = false;
    *(buf->dirty_next ? &buf->dirty_next->dirty_prev : &dirty_newest) =
        buf->dirty_prev;
    *(buf->dirty_prev ? &buf->dirty_prev->dirty_next : &dirty_oldest) =
        buf->dirty_next;
    dirty_count--;
}

// A page's worth from the page allocator, anything else from the heap.
static uint8_t *alloc_data(size_t size) {
    if (size == PAGE_SIZE) {
        uintptr_t paddr = pmm_alloc_page();
        return paddr ? phys_to_virt(paddr) : nullptr;
    }
    return kmalloc(size);
}

static void free_buf(struct buf *buf) {
    if (buf->size == PAGE_SIZE) {
        pmm_free_page((uintptr_t)buf->data - DMAP_BASE);
    } else {
        kfree(buf->data);
    }
    kfree(buf);
}

static bool can_grow() {
    size_t total = pmm_count_total_pages();
    return buf_count < total / 4 && pmm_count_free_pages() > total / 8;
}

static uint32_t count_sectors(const struct buf *buf) {
    return buf->size / SECTOR_SIZE;
}
static uint64_t get_lba(const struct buf *buf) {
    return buf->block * count_sectors(buf);
}

static int write_data(struct buf *buf) {
    return buf->dev->write(buf->dev, get_lba(buf), count_sectors(buf),
                           buf->data);
}

// The oldest unused buffer: a clean one if there is any, as it needs no
// writing.
static struct buf *find_oldest_unused() {
    struct buf *oldest_dirty = nullptr;
    for (struct buf *buf = oldest; buf; buf = buf->newer) {
        if (buf->refs) {
            continue;
        }
        if (!buf->dirty) {
            return buf;
        }
        if (!oldest_dirty) {
            oldest_dirty = buf;
        }
    }
    return oldest_dirty;
}

// The oldest unused buffer, out of the cache: written first if it was changed,
// with the cache locked meanwhile. Null if every one is in use.
static struct buf *evict_oldest() {
    struct buf *victim = find_oldest_unused();
    if (!victim) {
        return nullptr;
    }
    if (victim->dirty && write_data(victim) != 0) {
        printf("blk: %s: block %lu lost, cannot write it\n", victim->dev->name,
               victim->block);
    }
    mark_clean(victim); // written or lost, it leaves the dirty list
    remove_from_cache(victim);
    return victim;
}

// A buffer with room for size bytes, its data whatever was there: a new one, or
// once the cache is full, the oldest unused one's memory.
static struct buf *alloc_buf(size_t size) {
    // Take the old one's, if it is of that size
    struct buf *buf = can_grow() ? nullptr : evict_oldest();
    if (buf && buf->size == size) {
        return buf;
    }
    if (buf) {
        free_buf(buf);
    }

    // Allocate the buffer, then its data
    buf = kmalloc(sizeof(*buf));
    if (!buf) {
        return nullptr;
    }
    buf->size = size;
    buf->data = alloc_data(size);
    if (!buf->data) {
        kfree(buf);
        return nullptr;
    }
    return buf;
}

// A buffer found in the cache, for one more user, once its data is there. If
// its read fails, it is out of the cache already, and the last to look at it
// frees it.
static int use_found_buf(struct buf *buf) {
    lru_remove(buf);
    lru_add(buf);
    buf->refs++;
    while (buf->reading) {
        cond_wait(&read_done, &cache_lock);
    }
    int err = buf->error;
    if (err && --buf->refs == 0) {
        free_buf(buf);
    }
    return err;
}

// The data of a new buffer, marked reading, from the disk: the cache is
// unlocked meanwhile, and whoever wants this block waits for this read alone.
// If it fails, the buffer leaves the cache.
static int read_data(struct buf *buf) {
    int err =
        buf->dev->read(buf->dev, get_lba(buf), count_sectors(buf), buf->data);

    // Tell the waiters
    mutex_lock(&cache_lock);
    buf->reading = false;
    buf->error = err;
    if (err) {
        remove_from_cache(buf);
        if (--buf->refs == 0) {
            free_buf(buf);
        }
    }
    cond_broadcast(&read_done);
    mutex_unlock(&cache_lock);
    return err;
}

// The buffer for a block, from the cache or made; its data read if needs_data,
// else zeros.
static int get_buf(struct blkdev *dev, uint64_t block, size_t size,
                   bool needs_data, struct buf **out) {
    *out = nullptr;
    if (size == 0 || size % SECTOR_SIZE) {
        return -EINVAL;
    }

    // In the cache: wait if it is being read
    mutex_lock(&cache_lock);
    struct buf *buf = find_buf(dev, block, size);
    if (buf) {
        int err = use_found_buf(buf);
        mutex_unlock(&cache_lock);
        *out = err ? nullptr : buf;
        return err;
    }

    // Else get memory for one
    buf = alloc_buf(size);
    if (!buf) {
        mutex_unlock(&cache_lock);
        return -ENOMEM;
    }

    // Put it in the cache, marked as being read
    *buf = (struct buf){.dev = dev,
                        .block = block,
                        .size = size,
                        .data = buf->data,
                        .refs = 1,
                        .reading = needs_data};
    if (!needs_data) {
        memset(buf->data, 0, size);
    }
    add_to_cache(buf);
    mutex_unlock(&cache_lock);

    // Read it, outside the lock
    int err = needs_data ? read_data(buf) : 0;
    *out = err ? nullptr : buf;
    return err;
}

int buf_read(struct blkdev *dev, uint64_t block, size_t size,
             struct buf **out) {
    return get_buf(dev, block, size, true, out);
}

int buf_get(struct blkdev *dev, uint64_t block, size_t size, struct buf **out) {
    return get_buf(dev, block, size, false, out);
}

void buf_release(struct buf *buf) {
    mutex_lock(&cache_lock);
    buf->refs--;
    mutex_unlock(&cache_lock);
}

#define SYNC_BATCH_SIZE 64
// to sync_older: what was changed by the time it starts writing
#define SYNC_ALL UINT64_MAX

// The oldest of what was changed before `before`, for this caller to write: how
// many. Each is clean from now on, so a change while it is written makes it
// dirty again.
static int take_batch(struct buf **batch, uint64_t before) {
    int count = 0;
    mutex_lock(&cache_lock);
    while (count < SYNC_BATCH_SIZE && dirty_oldest &&
           dirty_oldest->dirty_since <= before) {
        struct buf *buf = dirty_oldest;
        mark_clean(buf);
        buf->refs++; // kept in the cache while written
        batch[count++] = buf;
    }
    mutex_unlock(&cache_lock);
    return count;
}

static void write_batch(struct buf **batch, int *errors, int count) {
    for (int i = 0; i < count; i++) {
        errors[i] = write_data(batch[i]);
    }
}

// Lets go of a batch; what could not be written is dirty again, for another try
// later. The first error, or 0.
static int release_batch(struct buf **batch, const int *errors, int count) {
    int first_err = 0;
    mutex_lock(&cache_lock);
    for (int i = 0; i < count; i++) {
        batch[i]->refs--;
        if (errors[i]) {
            mark_dirty(batch[i]);
            first_err = first_err ? first_err : errors[i];
        }
    }
    mutex_unlock(&cache_lock);
    return first_err;
}

// What was changed before `before`, written in the order it was changed: a
// batch at a time, with the cache unlocked while the disk works, so that
// finding a buffer need not wait for it.
static int sync_older(uint64_t before) {
    struct buf *batch[SYNC_BATCH_SIZE];
    int errors[SYNC_BATCH_SIZE];

    // One caller at a time; "all" is as of now, not as of the call: a write
    // that failed while this waited went back as a new change
    mutex_lock(&sync_lock);
    if (before == SYNC_ALL) {
        before = time_get_mono();
    }

    // Write batches until there is no more, or an error
    int err = 0;
    while (!err) {
        int count = take_batch(batch, before);
        if (count == 0) {
            break;
        }
        write_batch(batch, errors, count);
        err = release_batch(batch, errors, count);
    }
    mutex_unlock(&sync_lock);
    return err;
}

// changed buffers in a full cache: past it, who makes one writes them
#define MAX_DIRTY_COUNT 1024

void buf_mark_dirty(struct buf *buf) {
    mutex_lock(&cache_lock);
    mark_dirty(buf);
    bool too_many = dirty_count > MAX_DIRTY_COUNT && !can_grow();
    mutex_unlock(&cache_lock);
    if (too_many) {
        // what cannot be written stays changed, for the flusher to try
        sync_older(SYNC_ALL);
    }
}

// Then the disks' own caches emptied: what sync and fsync promise is on the
// medium.
int blk_sync() {
    int err = sync_older(SYNC_ALL);
    for (int i = 0; i < device_count; i++) {
        if (!devices[i]->parent_disk && devices[i]->flush) {
            int flush_err = devices[i]->flush(devices[i]);
            err = err ? err : flush_err;
        }
    }
    return err;
}

static const struct blkdev *get_disk(const struct blkdev *dev) {
    return dev->parent_disk ? dev->parent_disk : dev;
}

// What the cache holds of the disk dev is, or is part of, written if changed,
// then gone: after a write that went around it.
void blk_invalidate(struct blkdev *dev) {
    mutex_lock(&sync_lock); // nothing of it on its way out meanwhile
    mutex_lock(&cache_lock);
    for (struct buf *buf = oldest, *next; buf; buf = next) {
        next = buf->newer;
        if (buf->refs || get_disk(buf->dev) != get_disk(dev)) {
            continue;
        }
        if (buf->dirty) {
            write_data(buf);
        }
        mark_clean(buf);
        remove_from_cache(buf);
        free_buf(buf);
    }
    mutex_unlock(&cache_lock);
    mutex_unlock(&sync_lock);
}

// /dev/vda and the like: the sectors themselves, around the cache, which is
// flushed first and dropped after a write. Whole sectors go straight; the ends
// of a partial one are read.
#define BOUNCE_SIZE (64 * 1024)

// One piece, between user memory and the device, by way of bounce: whole
// sectors around it are read, unless a write is to replace them all.
static int transfer_piece(struct blkdev *dev, uint64_t offset, void *user_buf,
                          size_t len, uint8_t *bounce, bool write) {
    // Read whole sectors around the part asked for
    uint64_t lba = offset / SECTOR_SIZE;
    size_t skip = offset % SECTOR_SIZE;
    uint32_t sector_count = (skip + len + SECTOR_SIZE - 1) / SECTOR_SIZE;
    bool is_partial = skip || (skip + len) % SECTOR_SIZE;
    if (!write || is_partial) {
        int err = dev->read(dev, lba, sector_count, bounce);
        if (err) {
            return err;
        }
    }

    // Copy in and write, or copy out
    if (!write) {
        return copy_to_user(user_buf, bounce + skip, len) == 0 ? 0 : -EFAULT;
    }
    if (copy_from_user(bounce + skip, user_buf, len) != 0) {
        return -EFAULT;
    }
    return dev->write(dev, lba, sector_count, bounce);
}

static long blkfile_rw(struct file *file, void *user_buf, size_t len,
                       bool write) {
    // Stop at the device's end
    struct blkdev *dev = file->data;
    uint64_t offset = file->offset;
    uint64_t dev_size = dev->sectors * SECTOR_SIZE;
    if (offset >= dev_size) {
        // a write of 0 bytes would be tried forever
        return write && len ? -ENOSPC : 0;
    }
    if (len > dev_size - offset) {
        len = dev_size - offset;
    }

    // Get a buffer; write out the cache's changes first, not the disk's own
    // cache
    uint8_t *bounce = kmalloc(BOUNCE_SIZE);
    if (!bounce) {
        return -ENOMEM;
    }
    sync_older(SYNC_ALL);

    // Go piece by piece, each up to a sector's end
    size_t done = 0;
    int err = 0;
    while (done < len) {
        size_t room = BOUNCE_SIZE - (offset + done) % SECTOR_SIZE;
        size_t chunk = len - done < room ? len - done : room;
        err = transfer_piece(dev, offset + done, (char *)user_buf + done, chunk,
                             bounce, write);
        if (err) {
            break;
        }
        done += chunk;
    }

    // Drop the cache's copies, now stale
    kfree(bounce);
    if (write && done) {
        blk_invalidate(dev);
    }
    file->offset += done;
    return done ? (long)done : err;
}

static long blkfile_read(struct file *file, void *user_buf, size_t len) {
    return blkfile_rw(file, user_buf, len, false);
}

static long blkfile_write(struct file *file, const void *user_buf, size_t len) {
    return blkfile_rw(file, (void *)user_buf, len, true);
}

static long blkfile_size(struct file *file) {
    return ((struct blkdev *)file->data)->sectors * SECTOR_SIZE;
}

#define BLKRRPART    0x125f     // read the partition table again
#define BLKFLSBUF    0x1261     // forget what is cached of it
#define BLKSSZGET    0x1268     // the sector size
#define BLKGETSIZE64 0x80081272 // the device's size in bytes

static long blkfile_ioctl(struct file *file, unsigned long request,
                          void *user_arg) {
    struct blkdev *dev = file->data;
    switch (request) {
    case BLKGETSIZE64: {
        uint64_t size = dev->sectors * SECTOR_SIZE;
        return copy_to_user(user_arg, &size, sizeof size);
    }
    case BLKSSZGET: {
        int sector_size = SECTOR_SIZE;
        return copy_to_user(user_arg, &sector_size, sizeof sector_size);
    }
    case BLKFLSBUF:
        blk_invalidate(dev);
        return 0;
    case BLKRRPART:
        return blk_rescan(dev);
    default:
        return -ENOTTY;
    }
}

static const struct file_ops blkfile_ops = {
    .read = blkfile_read,
    .write = blkfile_write,
    .size = blkfile_size,
    .ioctl = blkfile_ioctl,
};

int blk_open(struct blkdev *dev, int flags, struct file **out) {
    return (*out = file_create(&blkfile_ops, flags, dev)) ? 0 : -ENOMEM;
}

int blk_get_index(const struct blkdev *dev) {
    for (int i = 0; i < device_count; i++) {
        if (devices[i] == dev) {
            return i;
        }
    }
    return -1;
}

#define FLUSH_INTERVAL (5 * NSEC) // as Linux's dirty_writeback_centisecs has it
// and its dirty_expire_centisecs: what is older goes
#define MAX_DIRTY_AGE (30 * NSEC)

static void *run_flusher(void *arg) {
    (void)arg;
    while (1) {
        // Sleep a while
        uint64_t flags = spin_lock_irqsave(&sched_lock);
        sleep_until(nullptr, time_get_mono() + FLUSH_INTERVAL);
        spin_unlock_irqrestore(&sched_lock, flags);

        // Write back what is due
        uint64_t now = time_get_mono();
        uint64_t before = now > MAX_DIRTY_AGE ? now - MAX_DIRTY_AGE : 0;
        sync_older(before);
    }
    return nullptr;
}

void blk_start_flusher() {
    if (!thread_create("flusher", run_flusher, nullptr, SCHED_OTHER, 0)) {
        printf("blk: cannot start flusher thread\n");
    }
}

void buf_forget(struct blkdev *dev, uint64_t block, size_t size) {
    mutex_lock(&cache_lock);
    struct buf *buf = find_buf(dev, block, size);

    // Not to be written; and unless someone uses it, gone
    if (buf) {
        mark_clean(buf);
        if (!buf->refs) {
            remove_from_cache(buf);
            free_buf(buf);
        }
    }
    mutex_unlock(&cache_lock);
}
