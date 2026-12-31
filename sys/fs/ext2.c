#include <stddef.h>
#include <stdint.h>

#include <blk.h>
#include <errno.h>
#include <ext2.h>
#include <kmalloc.h>
#include <kstring.h>
#include <ktime.h>
#include <memcmp.h>
#include <memcpy.h>
#include <memset.h>
#include <mutex.h>
#include <printf.h>
#include <vfs.h>

// ext2, revision 1. On-disk fields are little endian, as is x86. Changes go to
// the block cache, which writes them out later, in no set order: there is no
// journal.

#define EXT2_MAGIC        0xef53
#define EXT2_ROOT_INO     2
#define SUPERBLOCK_OFFSET 1024
#define SUPERBLOCK_SIZE   1024
// revision 0's: a larger one has ext4's fields after it
#define OLD_INODE_SIZE 128
// of i_block's 15 pointers: the last three lead to more
#define DIRECT_COUNT 12

#define INCOMPAT_FILETYPE    0x0002
#define RO_COMPAT_SPARSE     0x0001
#define RO_COMPAT_LARGE_FILE 0x0002
#define RO_COMPAT_BTREE_DIR  0x0004
#define RO_COMPAT_WRITABLE                                                     \
    (RO_COMPAT_SPARSE | RO_COMPAT_LARGE_FILE | RO_COMPAT_BTREE_DIR)

#define INDEX_FL 0x1000 // htree directory; we cannot maintain the index

#define FT_REG     1
#define FT_DIR     2
#define FT_SYMLINK 7

#define FAST_SYMLINK_MAX 60 // a target shorter than this lives in i_block
#define DIR_LINK_MAX     32000

// The directory entry's file type for a mode, by its S_IF* bits.
static uint8_t mode_to_file_type(uint32_t mode) {
    static const uint8_t types[16] = {
        [S_IFIFO >> 12] = 5,      [S_IFCHR >> 12] = 3,
        [S_IFDIR >> 12] = FT_DIR, [S_IFBLK >> 12] = 4,
        [S_IFREG >> 12] = FT_REG, [S_IFLNK >> 12] = FT_SYMLINK,
        [S_IFSOCK >> 12] = 6};
    return types[(mode & S_IFMT) >> 12];
}

static uint8_t file_type_to_dirent_type(uint8_t type) {
    static const uint8_t dirent_types[8] = {
        DT_UNKNOWN, DT_REG, DT_DIR, DT_CHR, DT_BLK, DT_FIFO, DT_SOCK, DT_LNK};
    return type < 8 ? dirent_types[type] : DT_UNKNOWN;
}

struct ext2_super {
    uint32_t inodes_count, blocks_count, r_blocks_count;
    uint32_t free_blocks_count, free_inodes_count;
    uint32_t first_data_block, log_block_size, log_frag_size;
    uint32_t blocks_per_group, frags_per_group, inodes_per_group;
    uint32_t mtime, wtime;
    uint16_t mnt_count, max_mnt_count, magic, state, errors, minor_rev;
    uint32_t lastcheck, checkinterval, creator_os, rev_level;
    uint16_t def_resuid, def_resgid;
    uint32_t first_ino;
    uint16_t inode_size, block_group_nr;
    uint32_t feature_compat, feature_incompat, feature_ro_compat;
    uint8_t uuid[16];
    uint8_t unused[0x274 - 0x78];
    uint8_t wtime_high, mtime_high; // ext4's: the times' bits 32-39
    uint8_t rest[SUPERBLOCK_SIZE - 0x276];
} __attribute__((packed));
static_assert(sizeof(struct ext2_super) == SUPERBLOCK_SIZE);

struct ext2_group {
    uint32_t block_bitmap, inode_bitmap, inode_table;
    uint16_t free_blocks, free_inodes, used_dirs, pad;
    uint32_t reserved[3];
} __attribute__((packed));

struct ext2_inode {
    uint16_t mode, uid;
    uint32_t size, atime, ctime, mtime, dtime;
    uint16_t gid, links_count;
    uint32_t blocks, flags, osd1;
    uint32_t block[15];
    uint32_t generation, file_acl, size_high, faddr;
    uint16_t blocks_high, file_acl_high, uid_high, gid_high; // Linux osd2
    uint16_t checksum_lo, reserved;
    // Past byte 128, in a larger inode: ext4's fields, those of them
    // extra_isize covers.
    uint16_t extra_isize, checksum_hi;
    // the epoch in bits 0-1, ns above
    uint32_t ctime_extra, mtime_extra, atime_extra;
    uint32_t crtime, crtime_extra; // when it was made
} __attribute__((packed));

struct ext2_dirent {
    uint32_t inode;
    uint16_t rec_len;
    uint8_t name_len, file_type;
    char name[];
} __attribute__((packed));

#define STATE_VALID 1 // cleanly unmounted
#define STATE_ERROR 2

struct ext2_fs {
    struct fs base;
    struct blkdev *dev;
    struct mutex lock; // everything below, and all I/O through the fs

    struct ext2_super super;
    struct ext2_group *groups; // each group's descriptor
    uint32_t group_count;
    uint32_t group_desc_block; // where the descriptors start
    uint32_t block_size;
    uint32_t inode_size;
    bool can_write; // its features allow it, whether mounted so or not
    // when it became writable: only then is it clean again at the end
    bool was_clean;
};

static struct ext2_fs *get_fs(struct vnode *vnode) {
    return (struct ext2_fs *)vnode->fs;
}
static struct ext2_inode *get_inode(struct vnode *vnode) { return vnode->priv; }

static uint32_t sectors_per_block(struct ext2_fs *fs) {
    return fs->block_size / SECTOR_SIZE;
}

// The most bytes a file may have. Without large_file, its size is 31 bits.
static uint64_t get_max_file_size(struct ext2_fs *fs) {
    return fs->super.feature_ro_compat & RO_COMPAT_LARGE_FILE
               ? (uint64_t)1 << 40
               : INT32_MAX;
}

// --- raw block access --------------------------------------------------------

// A place on the disk: a block, and a byte within it.
struct block_pos {
    uint64_t block;
    uint32_t offset;
};

// The place offset bytes into a table that starts at first_block.
static struct block_pos locate(struct ext2_fs *fs, uint64_t first_block,
                               uint64_t offset) {
    return (struct block_pos){first_block + offset / fs->block_size,
                              offset % fs->block_size};
}

static int read_bytes(struct ext2_fs *fs, struct block_pos pos, void *dest,
                      size_t len) {
    struct buf *buf;
    int err = buf_read(fs->dev, pos.block, fs->block_size, &buf);
    if (err) {
        return err;
    }
    memcpy(dest, buf->data + pos.offset, len);
    buf_release(buf);
    return 0;
}

// src null writes zeros.
static int write_bytes(struct ext2_fs *fs, struct block_pos pos,
                       const void *src, size_t len) {
    // Get the block's buffer: read, unless nothing of the old is to be kept
    struct buf *buf;
    bool is_whole = len == fs->block_size;
    int err = is_whole ? buf_get(fs->dev, pos.block, fs->block_size, &buf)
                       : buf_read(fs->dev, pos.block, fs->block_size, &buf);
    if (err) {
        return err;
    }

    // Change it: the cache writes it out later
    if (src) {
        memcpy(buf->data + pos.offset, src, len);
    } else {
        memset(buf->data + pos.offset, 0, len);
    }
    buf_mark_dirty(buf);
    buf_release(buf);
    return 0;
}

// --- the superblock and the group descriptors --------------------------------

static int read_super(struct blkdev *dev, struct ext2_super *super) {
    struct buf *buf;
    int err = buf_read(dev, SUPERBLOCK_OFFSET / SUPERBLOCK_SIZE,
                       SUPERBLOCK_SIZE, &buf);
    if (err) {
        return err;
    }
    memcpy(super, buf->data, sizeof(*super));
    buf_release(buf);
    return 0;
}

static struct block_pos locate_group(struct ext2_fs *fs, uint32_t group) {
    return locate(fs, fs->group_desc_block, group * sizeof(struct ext2_group));
}

static int read_groups(struct ext2_fs *fs) {
    int err = 0;
    for (uint32_t group = 0; group < fs->group_count && !err; group++) {
        err = read_bytes(fs, locate_group(fs, group), &fs->groups[group],
                         sizeof(fs->groups[group]));
    }
    return err;
}

static int sync_super(struct ext2_fs *fs) {
    struct buf *buf;
    int err = buf_read(fs->dev, SUPERBLOCK_OFFSET / SUPERBLOCK_SIZE,
                       SUPERBLOCK_SIZE, &buf);
    if (err) {
        return err;
    }
    memcpy(buf->data, &fs->super, sizeof(fs->super));
    buf_mark_dirty(buf);
    buf_release(buf);
    return 0;
}

// Counts changed: the group's, and the superblock's totals.
static int sync_counts(struct ext2_fs *fs, uint32_t group) {
    int err = write_bytes(fs, locate_group(fs, group), &fs->groups[group],
                          sizeof(fs->groups[group]));
    return err ? err : sync_super(fs);
}

// --- inodes ------------------------------------------------------------------

// Where an inode is, in the table of its group.
static int locate_inode(struct ext2_fs *fs, uint32_t ino,
                        struct block_pos *pos) {
    uint32_t group = (ino - 1) / fs->super.inodes_per_group;
    uint32_t index = (ino - 1) % fs->super.inodes_per_group;
    if (ino == 0 || group >= fs->group_count) {
        return -ENOENT;
    }
    *pos = locate(fs, fs->groups[group].inode_table,
                  (uint64_t)index * fs->inode_size);
    return 0;
}

// How much of struct ext2_inode the disk has: one of 128 bytes ends before the
// extra fields.
static size_t get_inode_len(struct ext2_fs *fs) {
    return fs->inode_size < sizeof(struct ext2_inode)
               ? fs->inode_size
               : sizeof(struct ext2_inode);
}

static int read_inode(struct ext2_fs *fs, uint32_t ino,
                      struct ext2_inode *inode) {
    // what the disk does not have reads as zero, extra_isize too
    memset(inode, 0, sizeof(*inode));
    struct block_pos pos;
    int err = locate_inode(fs, ino, &pos);
    return err ? err : read_bytes(fs, pos, inode, get_inode_len(fs));
}

static int write_inode(struct ext2_fs *fs, uint32_t ino,
                       const struct ext2_inode *inode) {
    struct block_pos pos;
    int err = locate_inode(fs, ino, &pos);
    return err ? err : write_bytes(fs, pos, inode, get_inode_len(fs));
}

static uint64_t get_file_size(struct ext2_fs *fs,
                              const struct ext2_inode *inode) {
    bool has_high = S_ISREG(inode->mode) &&
                    (fs->super.feature_ro_compat & RO_COMPAT_LARGE_FILE);
    return inode->size | (has_high ? (uint64_t)inode->size_high << 32 : 0);
}

// --- time stamps -------------------------------------------------------------

// ctime_extra to atime_extra
#define TIMES_END  offsetof(struct ext2_inode, crtime)
#define CRTIME_END sizeof(struct ext2_inode)

// Whether the inode has the extra fields up to end: inside it, and inside
// extra_isize.
static bool has_extra_fields(struct ext2_fs *fs, const struct ext2_inode *inode,
                             size_t end) {
    return end <= fs->inode_size &&
           end <= OLD_INODE_SIZE + (size_t)inode->extra_isize;
}

// The 32 bits are signed, as Linux has them: 1901 to 2038. An extra field adds
// two bits above them, to 2446, and the nanoseconds.
static int64_t decode_time(uint32_t low, uint32_t extra, uint32_t *ns) {
    *ns = extra >> 2 < NSEC ? extra >> 2 : 0;
    return (int32_t)low + ((int64_t)(extra & 3) << 32);
}

struct encoded_time {
    uint32_t low, extra;
};

static int64_t clamp(int64_t value, int64_t min, int64_t max) {
    if (value < min) {
        return min;
    }
    return value > max ? max : value;
}

// A time as the inode holds it, or the nearest it can past its range; with
// extra bits if it has room for them.
static struct encoded_time encode_time(int64_t sec, uint32_t ns,
                                       bool has_extra) {
    sec = clamp(sec, INT32_MIN, INT32_MAX + (has_extra ? 3LL << 32 : 0));
    uint32_t low = (uint32_t)sec;
    uint32_t epoch = (uint32_t)((sec - (int32_t)low) >> 32);
    return (struct encoded_time){low, epoch | ns << 2};
}

// The superblock's: the 32 bits unsigned, and ext4's byte above them into high;
// to 36812.
static uint32_t encode_super_time(uint8_t *high) {
    int64_t now = clamp(time_get_real() / NSEC, 0, 0xffffffffffLL);
    *high = now >> 32;
    return (uint32_t)now;
}

static void set_owner(struct ext2_inode *inode, uint32_t uid, uint32_t gid) {
    inode->uid = (uint16_t)uid;
    inode->uid_high = uid >> 16;
    inode->gid = (uint16_t)gid;
    inode->gid_high = gid >> 16;
}

// What the vnode says now, into the inode and to its table.
static int sync_vnode(struct vnode *vnode) {
    struct ext2_fs *fs = get_fs(vnode);
    struct ext2_inode *inode = get_inode(vnode);

    // Copy the size, links, mode and owner
    inode->size = (uint32_t)vnode->size;
    if (S_ISREG(vnode->mode)) {
        inode->size_high = vnode->size >> 32;
    }
    inode->links_count = vnode->nlink;
    inode->mode = vnode->mode;
    set_owner(inode, vnode->uid, vnode->gid);

    // Copy the times
    bool has_extra = has_extra_fields(fs, inode, TIMES_END);
    struct encoded_time atime =
        encode_time(vnode->atime, vnode->atime_ns, has_extra);
    struct encoded_time mtime =
        encode_time(vnode->mtime, vnode->mtime_ns, has_extra);
    struct encoded_time ctime =
        encode_time(vnode->ctime, vnode->ctime_ns, has_extra);
    inode->atime = atime.low;
    inode->mtime = mtime.low;
    inode->ctime = ctime.low;
    if (has_extra) {
        inode->atime_extra = atime.extra;
        inode->mtime_extra = mtime.extra;
        inode->ctime_extra = ctime.extra;
    }

    // Write the inode
    return write_inode(fs, vnode->ino, inode);
}

// --- allocation --------------------------------------------------------------

// The first of the bitmap's bits that is 0, or bit_count if none is.
static uint32_t find_free_bit(const uint8_t *bitmap, uint32_t bit_count) {
    for (uint32_t i = 0; i < bit_count; i++) {
        if (bitmap[i / 8] == 0xff) {
            i |= 7; // nothing free in this byte: on to the next
        } else if (!(bitmap[i / 8] & 1u << i % 8)) {
            return i;
        }
    }
    return bit_count;
}

// Takes the first free bit of a bitmap block, which has bit_count of them;
// -ENOSPC if none is.
static int take_free_bit(struct ext2_fs *fs, uint32_t bitmap,
                         uint32_t bit_count, uint32_t *bit) {
    struct buf *buf;
    int err = buf_read(fs->dev, bitmap, fs->block_size, &buf);
    if (err) {
        return err;
    }
    *bit = find_free_bit(buf->data, bit_count);
    if (*bit < bit_count) {
        buf->data[*bit / 8] |= (uint8_t)(1u << (*bit % 8));
        buf_mark_dirty(buf);
    } else {
        err = -ENOSPC;
    }
    buf_release(buf);
    return err;
}

static int clear_bit(struct ext2_fs *fs, uint32_t bitmap, uint32_t bit) {
    struct buf *buf;
    int err = buf_read(fs->dev, bitmap, fs->block_size, &buf);
    if (err) {
        return err;
    }
    buf->data[bit / 8] &= (uint8_t)~(1u << (bit % 8));
    buf_mark_dirty(buf);
    buf_release(buf);
    return 0;
}

// A zeroed block for the file: what its last owner wrote is not ours to show.
static int alloc_block(struct ext2_fs *fs, struct ext2_inode *inode,
                       uint32_t *out) {
    struct ext2_super *super = &fs->super;
    for (uint32_t i = 0; i < fs->group_count; i++) {
        // Find a group with a free block; the last one may be shorter than the
        // rest
        struct ext2_group *group = &fs->groups[i];
        if (!group->free_blocks) {
            continue;
        }
        uint32_t first = super->first_data_block + i * super->blocks_per_group;
        uint32_t blocks_left = super->blocks_count - first;
        uint32_t block_count = blocks_left < super->blocks_per_group
                                   ? blocks_left
                                   : super->blocks_per_group;

        // Take its bit
        uint32_t bit;
        int err = take_free_bit(fs, group->block_bitmap, block_count, &bit);
        if (err == -ENOSPC) {
            continue;
        }
        if (err) {
            return err;
        }

        // Count it; zero it
        *out = first + bit;
        group->free_blocks--;
        super->free_blocks_count--;
        inode->blocks += sectors_per_block(fs);
        err = sync_counts(fs, i);
        return err ? err
                   : write_bytes(fs, (struct block_pos){*out, 0}, nullptr,
                                 fs->block_size);
    }
    return -ENOSPC;
}

static int free_block(struct ext2_fs *fs, struct ext2_inode *inode,
                      uint32_t block) {
    struct ext2_super *super = &fs->super;
    if (block < super->first_data_block || block >= super->blocks_count) {
        return -EIO; // a damaged inode: there is no such block
    }
    // what it held is nothing to write now
    buf_forget(fs->dev, block, fs->block_size);

    // Clear its bit
    uint32_t group =
        (block - super->first_data_block) / super->blocks_per_group;
    uint32_t bit = (block - super->first_data_block) % super->blocks_per_group;
    int err = clear_bit(fs, fs->groups[group].block_bitmap, bit);
    if (err) {
        return err;
    }

    // Count it back
    fs->groups[group].free_blocks++;
    super->free_blocks_count++;
    inode->blocks -= sectors_per_block(fs);
    return sync_counts(fs, group);
}

// The number of a free inode, which is ours now, and all zeros on the disk.
static int alloc_inode(struct ext2_fs *fs, bool is_dir, uint32_t *ino) {
    struct ext2_super *super = &fs->super;
    for (uint32_t i = 0; i < fs->group_count; i++) {
        // Find a group with a free inode: take its bit
        struct ext2_group *group = &fs->groups[i];
        if (!group->free_inodes) {
            continue;
        }
        uint32_t bit;
        int err = take_free_bit(fs, group->inode_bitmap,
                                super->inodes_per_group, &bit);
        if (err == -ENOSPC) {
            continue;
        }
        if (err) {
            return err;
        }

        // Count it; its number
        *ino = i * super->inodes_per_group + bit + 1;
        group->free_inodes--;
        group->used_dirs += is_dir;
        super->free_inodes_count--;
        if ((err = sync_counts(fs, i)) != 0) {
            return err;
        }

        // Clear the whole of it, including any space past our struct
        struct block_pos pos;
        err = locate_inode(fs, *ino, &pos);
        return err ? err : write_bytes(fs, pos, nullptr, fs->inode_size);
    }
    return -ENOSPC;
}

static int free_inode(struct ext2_fs *fs, uint32_t ino, bool is_dir) {
    // Clear its bit
    uint32_t group = (ino - 1) / fs->super.inodes_per_group;
    uint32_t bit = (ino - 1) % fs->super.inodes_per_group;
    int err = clear_bit(fs, fs->groups[group].inode_bitmap, bit);
    if (err) {
        return err;
    }

    // Count it back
    fs->groups[group].free_inodes++;
    fs->groups[group].used_dirs -= is_dir;
    fs->super.free_inodes_count++;
    return sync_counts(fs, group);
}

// --- block mapping -----------------------------------------------------------

// The disk's block that holds block fblock of the file, 0 for a hole; with
// alloc, a hole gets one.
static int map_block(struct ext2_fs *fs, struct ext2_inode *inode,
                     uint64_t fblock, bool alloc, uint32_t *out) {
    uint32_t ptrs_per_block = fs->block_size / 4;
    int err;

    // Find the inode's pointer that leads to it, and through how many levels of
    // blocks. span is how many of the file's blocks one pointer at that level
    // covers
    uint32_t *slot;
    int level = 0;
    uint64_t span = 1;
    if (fblock < DIRECT_COUNT) {
        slot = &inode->block[fblock];
    } else {
        fblock -= DIRECT_COUNT;
        for (level = 1, span = ptrs_per_block; level <= 3 && fblock >= span;
             level++) {
            fblock -= span;
            span *= ptrs_per_block;
        }
        if (level > 3) {
            return -EFBIG;
        }
        slot = &inode->block[DIRECT_COUNT + level - 1];
    }
    if (!*slot && alloc && (err = alloc_block(fs, inode, slot)) != 0) {
        return err;
    }

    // Go down, a pointer from each block
    uint32_t block = *slot;
    for (; level > 0 && block; level--) {
        span /= ptrs_per_block;
        struct block_pos pos = {block, fblock / span * 4};
        fblock %= span;
        uint32_t next;
        if ((err = read_bytes(fs, pos, &next, 4)) != 0) {
            return err;
        }
        if (!next && alloc) {
            if ((err = alloc_block(fs, inode, &next)) != 0 ||
                (err = write_bytes(fs, pos, &next, 4)) != 0) {
                return err;
            }
        }
        block = next;
    }
    *out = block;
    return 0;
}

// Frees block and, if level says it is a block of pointers, all below it.
static int free_tree(struct ext2_fs *fs, struct ext2_inode *inode,
                     uint32_t block, int level) {
    if (!block) {
        return 0;
    }
    if (level > 0) {
        uint32_t *ptrs = kmalloc(fs->block_size);
        if (!ptrs) {
            return -ENOMEM;
        }
        int err =
            read_bytes(fs, (struct block_pos){block, 0}, ptrs, fs->block_size);
        for (uint32_t i = 0; !err && i < fs->block_size / 4; i++) {
            err = free_tree(fs, inode, ptrs[i], level - 1);
        }
        kfree(ptrs);
        if (err) {
            return err;
        }
    }
    return free_block(fs, inode, block);
}

// Whether i_block holds block numbers: not for devices and short symlinks.
static bool has_blocks(struct vnode *vnode) {
    uint32_t type = vnode->mode & S_IFMT;
    return type == S_IFREG || type == S_IFDIR ||
           (type == S_IFLNK && get_inode(vnode)->blocks != 0);
}

// Frees what of the tree at *slot lies at or past block keep; base is the
// first file block the tree covers.
static int trim_tree(struct ext2_fs *fs, struct ext2_inode *inode,
                     uint32_t *slot, int level, uint64_t base, uint64_t keep) {
    // All of it goes, or none of it
    if (!*slot) {
        return 0;
    }
    if (base >= keep) {
        int err = free_tree(fs, inode, *slot, level);
        *slot = 0;
        return err;
    }
    if (level == 0) {
        return 0;
    }

    // Count the blocks under each child
    uint32_t ptrs_per_block = fs->block_size / 4;
    uint64_t span = 1;
    for (int i = 1; i < level; i++) {
        span *= ptrs_per_block;
    }

    // Trim the children that reach past keep
    uint32_t *ptrs = kmalloc(fs->block_size);
    if (!ptrs) {
        return -ENOMEM;
    }
    struct block_pos pos = {*slot, 0};
    int err = read_bytes(fs, pos, ptrs, fs->block_size);
    for (uint32_t i = 0; !err && i < ptrs_per_block; i++) {
        if (base + (i + 1) * span > keep) {
            err = trim_tree(fs, inode, &ptrs[i], level - 1, base + i * span,
                            keep);
        }
    }
    if (!err) {
        err = write_bytes(fs, pos, ptrs, fs->block_size);
    }
    kfree(ptrs);
    return err;
}

// Frees every block of the file at or past block keep.
static int free_blocks_from(struct ext2_fs *fs, struct ext2_inode *inode,
                            uint64_t keep) {
    int err = 0;
    for (int i = 0; i < DIRECT_COUNT && !err; i++) {
        err = trim_tree(fs, inode, &inode->block[i], 0, i, keep);
    }
    uint64_t base = DIRECT_COUNT, span = fs->block_size / 4;
    for (int level = 1; level <= 3 && !err; level++) {
        err = trim_tree(fs, inode, &inode->block[DIRECT_COUNT + level - 1],
                        level, base, keep);
        base += span;
        span *= fs->block_size / 4;
    }
    return err;
}

// Zeros the rest of the block that a file's new end is in, so that it reads so
// if the file grows.
static int zero_after_end(struct vnode *vnode, uint64_t size) {
    struct ext2_fs *fs = get_fs(vnode);
    uint32_t tail = size % fs->block_size;
    uint32_t block = 0;
    int err = tail ? map_block(fs, get_inode(vnode), size / fs->block_size,
                               false, &block)
                   : 0;
    if (err || !block) {
        return err;
    }
    return write_bytes(fs, (struct block_pos){block, tail}, nullptr,
                       fs->block_size - tail);
}

static int truncate_locked(struct vnode *vnode, uint64_t size) {
    struct ext2_fs *fs = get_fs(vnode);
    struct ext2_inode *inode = get_inode(vnode);
    int err = 0;
    if (!has_blocks(vnode)) {
        // A short symlink keeps its target in the inode, not in blocks
        if (size == 0) {
            memset(inode->block, 0, sizeof(inode->block));
        }
    } else if (size < vnode->size) {
        // Free the blocks past the new end; zero the rest of the last one
        err = free_blocks_from(fs, inode,
                               (size + fs->block_size - 1) / fs->block_size);
        if (!err) {
            err = zero_after_end(vnode, size);
        }
    }

    // Put the new size in the inode
    vnode->size = size;
    int sync_err = sync_vnode(vnode);
    return err ? err : sync_err;
}

// --- file data ---------------------------------------------------------------

static long read_locked(struct vnode *vnode, void *buf, size_t len,
                        uint64_t offset) {
    struct ext2_fs *fs = get_fs(vnode);
    uint8_t *dest = buf;

    // Read up to the end only
    if (offset >= vnode->size) {
        return 0;
    }
    if (len > vnode->size - offset) {
        len = vnode->size - offset;
    }

    size_t done = 0;
    while (done < len) {
        // Find the block, and how much of it
        struct block_pos in_file = locate(fs, 0, offset + done);
        size_t chunk = fs->block_size - in_file.offset;
        if (chunk > len - done) {
            chunk = len - done;
        }

        // Read it, or zeros for a hole
        uint32_t block;
        int err = map_block(fs, get_inode(vnode), in_file.block, false, &block);
        if (!err && block) {
            err = read_bytes(fs, (struct block_pos){block, in_file.offset},
                             dest + done, chunk);
        } else if (!err) {
            memset(dest + done, 0, chunk);
        }
        if (err) {
            return done ? (long)done : err;
        }
        done += chunk;
    }
    return done;
}

static long write_locked(struct vnode *vnode, const void *buf, size_t len,
                         uint64_t offset) {
    struct ext2_fs *fs = get_fs(vnode);
    const uint8_t *src = buf;

    // Stop at the largest size a file may have
    uint64_t max_size = get_max_file_size(fs);
    if (offset >= max_size) {
        return -EFBIG;
    }
    if (len > max_size - offset) {
        len = max_size - offset;
    }

    // Write block by block, allocating what is missing
    size_t done = 0;
    int err = 0;
    while (done < len) {
        struct block_pos in_file = locate(fs, 0, offset + done);
        size_t chunk = fs->block_size - in_file.offset;
        if (chunk > len - done) {
            chunk = len - done;
        }
        uint32_t block;
        err = map_block(fs, get_inode(vnode), in_file.block, true, &block);
        if (!err) {
            err = write_bytes(fs, (struct block_pos){block, in_file.offset},
                              src + done, chunk);
        }
        if (err) {
            break;
        }
        done += chunk;
        if (offset + done > vnode->size) {
            vnode->size = offset + done;
        }
    }

    // Store the inode, even after an error: its count of blocks and the
    // pointers changed too
    int sync_err = sync_vnode(vnode);
    if (done) {
        return done;
    }
    return err ? err : sync_err;
}

// --- directories -------------------------------------------------------------

// The bytes an entry takes: its header and name, up to a multiple of 4.
static size_t get_entry_size(size_t name_len) {
    return (sizeof(struct ext2_dirent) + name_len + 3) & ~(size_t)3;
}

// The next entry in use from *pos on, which goes past it: 1, or 0 at the end.
static int read_next_entry(struct vnode *dir, uint64_t *pos,
                           struct vfs_dirent *out) {
    struct ext2_fs *fs = get_fs(dir);
    while (*pos < dir->size) {
        // Read the entry, with the longest name there may be; none crosses its
        // block's end
        uint8_t raw[sizeof(struct ext2_dirent) + NAME_MAX + 1];
        struct ext2_dirent *entry = (struct ext2_dirent *)raw;
        size_t block_left = fs->block_size - *pos % fs->block_size;
        long got = read_locked(
            dir, raw, block_left < sizeof(raw) ? block_left : sizeof(raw),
            *pos);
        if (got < (long)sizeof(*entry)) {
            return got < 0 ? (int)got : -EIO;
        }

        // Check its lengths; damaged ones end it, rather than a loop
        bool is_ok = entry->rec_len >= sizeof(*entry) + entry->name_len &&
                     entry->rec_len <= block_left && entry->rec_len % 4 == 0;
        if (!is_ok) {
            return -EIO;
        }
        *pos += entry->rec_len;
        if (!entry->inode) {
            continue; // room left by one removed
        }

        // Give it
        out->ino = entry->inode;
        out->type = file_type_to_dirent_type(entry->file_type);
        memcpy(out->name, entry->name, entry->name_len);
        out->name[entry->name_len] = '\0';
        return 1;
    }
    return 0;
}

static bool is_same_name(const char *entry_name, const char *name, size_t len) {
    return strlen(entry_name) == len && memcmp(entry_name, name, len) == 0;
}

static int lookup_locked(struct vnode *dir, const char *name, size_t len,
                         uint64_t *ino) {
    struct vfs_dirent *entry = kmalloc(sizeof(*entry));
    if (!entry) {
        return -ENOMEM;
    }

    // Compare each entry's name
    uint64_t pos = 0;
    int got, err = -ENOENT;
    while ((got = read_next_entry(dir, &pos, entry)) > 0) {
        if (is_same_name(entry->name, name, len)) {
            *ino = entry->ino;
            err = 0;
            break;
        }
    }
    kfree(entry);
    return got < 0 ? got : err;
}

// 0 if dir has nothing of that name yet, -EEXIST if it has.
static int check_name_is_free(struct vnode *dir, const char *name, size_t len) {
    uint64_t ino;
    int err = lookup_locked(dir, name, len, &ino);
    if (err == 0) {
        return -EEXIST;
    }
    return err == -ENOENT ? 0 : err;
}

// The block of dir numbered fblock, in a buffer; null for a hole.
static int read_dir_block(struct vnode *dir, uint64_t fblock,
                          struct buf **out) {
    struct ext2_fs *fs = get_fs(dir);
    uint32_t block;
    *out = nullptr;
    int err = map_block(fs, get_inode(dir), fblock, false, &block);
    return err || !block ? err : buf_read(fs->dev, block, fs->block_size, out);
}

// An entry in its block, and the one before it there, or null. buf is held
// until released.
struct found_entry {
    struct buf *buf;
    struct ext2_dirent *entry, *prev;
};

static int find_entry(struct vnode *dir, const char *name, size_t len,
                      struct found_entry *found) {
    struct ext2_fs *fs = get_fs(dir);
    for (uint64_t fblock = 0; fblock < dir->size / fs->block_size; fblock++) {
        // Read the block
        int err = read_dir_block(dir, fblock, &found->buf);
        if (err) {
            return err;
        }
        if (!found->buf) {
            continue;
        }

        // Go through its entries
        found->prev = nullptr;
        for (uint32_t offset = 0; offset < fs->block_size;) {
            struct ext2_dirent *entry =
                (struct ext2_dirent *)(found->buf->data + offset);
            if (entry->rec_len == 0) {
                break; // damaged; do not spin
            }
            if (entry->inode && entry->name_len == len &&
                memcmp(entry->name, name, len) == 0) {
                found->entry = entry;
                return 0;
            }
            found->prev = entry;
            offset += entry->rec_len;
        }
        buf_release(found->buf);
    }
    return -ENOENT;
}

// Room for size bytes in a block of entries: an unused one, or what one in use
// does not need, cut off it. Null if there is none so big.
static struct ext2_dirent *find_room(uint8_t *data, uint32_t block_size,
                                     size_t size) {
    for (uint32_t offset = 0; offset < block_size;) {
        struct ext2_dirent *entry = (struct ext2_dirent *)(data + offset);
        if (entry->rec_len == 0) {
            return nullptr; // damaged; do not spin
        }
        size_t used_size = entry->inode ? get_entry_size(entry->name_len) : 0;
        if (entry->rec_len - used_size >= size) {
            if (!used_size) {
                return entry;
            }
            struct ext2_dirent *rest =
                (struct ext2_dirent *)(data + offset + used_size);
            rest->rec_len = entry->rec_len - used_size;
            entry->rec_len = used_size;
            return rest;
        }
        offset += entry->rec_len;
    }
    return nullptr;
}

// One more block for dir, a single unused entry filling it.
static int add_dir_block(struct vnode *dir, struct buf **out) {
    struct ext2_fs *fs = get_fs(dir);
    uint32_t block;
    int err =
        map_block(fs, get_inode(dir), dir->size / fs->block_size, true, &block);
    if (!err) {
        err = buf_read(fs->dev, block, fs->block_size, out);
    }
    if (err) {
        return err;
    }
    ((struct ext2_dirent *)(*out)->data)->rec_len = fs->block_size;
    dir->size += fs->block_size;
    return 0;
}

static int add_entry(struct vnode *dir, const char *name, size_t len,
                     uint32_t ino, uint8_t type) {
    // Find room in the blocks there are
    struct ext2_fs *fs = get_fs(dir);
    size_t size = get_entry_size(len);
    struct buf *buf = nullptr;
    struct ext2_dirent *entry = nullptr;
    for (uint64_t fblock = 0; !entry && fblock < dir->size / fs->block_size;
         fblock++) {
        int err = read_dir_block(dir, fblock, &buf);
        if (err) {
            return err;
        }
        entry = buf ? find_room(buf->data, fs->block_size, size) : nullptr;
        if (buf && !entry) {
            buf_release(buf);
        }
    }

    // None: add a block
    if (!entry) {
        int err = add_dir_block(dir, &buf);
        if (err) {
            return err;
        }
        entry = (struct ext2_dirent *)buf->data;
    }

    // Fill it in
    entry->inode = ino;
    entry->name_len = len;
    entry->file_type = type;
    memcpy(entry->name, name, len);
    buf_mark_dirty(buf);
    buf_release(buf);
    get_inode(dir)->flags &= ~INDEX_FL; // any htree index would now be stale
    return sync_vnode(dir);
}

static int remove_entry(struct vnode *dir, const char *name, size_t len) {
    struct found_entry found;
    int err = find_entry(dir, name, len, &found);
    if (err) {
        return err;
    }

    // The one before takes its room; the first in a block stays, unused
    if (found.prev) {
        found.prev->rec_len += found.entry->rec_len;
    } else {
        found.entry->inode = 0;
    }
    buf_mark_dirty(found.buf);
    buf_release(found.buf);
    get_inode(dir)->flags &= ~INDEX_FL;
    return sync_vnode(dir);
}

// Points an existing entry at another inode.
static int retarget_entry(struct vnode *dir, const char *name, size_t len,
                          uint32_t ino, uint8_t type) {
    struct found_entry found;
    int err = find_entry(dir, name, len, &found);
    if (err) {
        return err;
    }
    found.entry->inode = ino;
    found.entry->file_type = type;
    buf_mark_dirty(found.buf);
    buf_release(found.buf);
    return 0;
}

// 0 if dir has nothing but "." and "..", -ENOTEMPTY if it has.
static int check_is_empty(struct vnode *dir) {
    struct vfs_dirent *entry = kmalloc(sizeof(*entry));
    if (!entry) {
        return -ENOMEM;
    }
    uint64_t pos = 0;
    int got;
    while ((got = read_next_entry(dir, &pos, entry)) > 0) {
        bool is_dot = is_same_name(entry->name, ".", 1) ||
                      is_same_name(entry->name, "..", 2);
        if (!is_dot) {
            break;
        }
    }
    kfree(entry);
    if (got < 0) {
        return got;
    }
    return got > 0 ? -ENOTEMPTY : 0;
}

// --- new inodes --------------------------------------------------------------

// A number for a new inode, and the inode itself, filled in but not written
// yet.
static int make_inode(struct ext2_fs *fs, uint32_t mode, uint16_t links_count,
                      uint32_t uid, uint32_t gid, uint32_t *ino,
                      struct ext2_inode *inode) {
    int err = alloc_inode(fs, S_ISDIR(mode), ino);
    if (err) {
        return err;
    }
    memset(inode, 0, sizeof(*inode));
    inode->mode = mode;
    inode->links_count = links_count;
    // as mke2fs makes them
    inode->extra_isize = fs->inode_size > OLD_INODE_SIZE ? 32 : 0;
    set_owner(inode, uid, gid);

    // Every time of it is now
    int64_t now;
    uint32_t now_ns;
    vfs_get_time(&now, &now_ns);
    bool has_extra = has_extra_fields(fs, inode, CRTIME_END);
    struct encoded_time time = encode_time(now, now_ns, has_extra);
    inode->atime = inode->mtime = inode->ctime = inode->crtime = time.low;
    if (has_extra) {
        inode->atime_extra = inode->mtime_extra = inode->ctime_extra =
            inode->crtime_extra = time.extra;
    }
    return 0;
}

// A new inode that got no name, given back: its block, if it has one, then its
// number.
static void undo_make_inode(struct ext2_fs *fs, uint32_t ino,
                            struct ext2_inode *inode) {
    bool is_dir = S_ISDIR(inode->mode);
    if (inode->blocks) {
        free_block(fs, inode, inode->block[0]);
    }
    memset(inode, 0, sizeof(*inode));
    write_inode(fs, ino, inode);
    free_inode(fs, ino, is_dir);
}

// A new inode, written, and named in dir.
static int write_new_inode(struct vnode *dir, const char *name, size_t len,
                           uint32_t ino, const struct ext2_inode *inode) {
    int err = write_inode(get_fs(dir), ino, inode);
    return err ? err
               : add_entry(dir, name, len, ino, mode_to_file_type(inode->mode));
}

// Devices keep their number in i_block, as Linux does: the old 8:8 form
// in block[0] when it fits, else the new one in block[1].
static void set_rdev(struct ext2_inode *inode, uint64_t rdev) {
    inode->block[rdev < 0x10000 ? 0 : 1] = rdev;
}

// A new directory: its block, which holds . and .., then itself, named in dir.
static int write_new_dir(struct vnode *dir, const char *name, size_t len,
                         uint32_t ino, struct ext2_inode *inode) {
    struct ext2_fs *fs = get_fs(dir);
    int err = alloc_block(fs, inode, &inode->block[0]);
    if (err) {
        return err;
    }
    inode->size = fs->block_size;

    // Lay out . and ..: the last entry takes the rest of the block
    uint8_t entries[24] = {0};
    size_t dot_size = get_entry_size(1);
    struct ext2_dirent *dot = (struct ext2_dirent *)entries;
    struct ext2_dirent *dotdot = (struct ext2_dirent *)(entries + dot_size);
    *dot = (struct ext2_dirent){ino, dot_size, 1, FT_DIR};
    *dotdot =
        (struct ext2_dirent){dir->ino, fs->block_size - dot_size, 2, FT_DIR};
    memcpy(dot->name, ".", 1);
    memcpy(dotdot->name, "..", 2);

    // Write them, then the inode and its name
    err = write_bytes(fs, (struct block_pos){inode->block[0], 0}, entries,
                      sizeof(entries));
    return err ? err : write_new_inode(dir, name, len, ino, inode);
}

// --- vnode operations --------------------------------------------------------

static long ext2_read(struct vnode *vnode, void *buf, size_t len,
                      uint64_t offset) {
    struct ext2_fs *fs = get_fs(vnode);
    mutex_lock(&fs->lock);
    long got = read_locked(vnode, buf, len, offset);
    mutex_unlock(&fs->lock);
    return got;
}

static long ext2_write(struct vnode *vnode, const void *buf, size_t len,
                       uint64_t offset) {
    struct ext2_fs *fs = get_fs(vnode);
    mutex_lock(&fs->lock);
    long done = write_locked(vnode, buf, len, offset);
    mutex_unlock(&fs->lock);
    return done;
}

static int ext2_truncate(struct vnode *vnode, uint64_t size) {
    struct ext2_fs *fs = get_fs(vnode);
    if (size > get_max_file_size(fs)) {
        return -EFBIG;
    }
    mutex_lock(&fs->lock);
    int err = truncate_locked(vnode, size);
    mutex_unlock(&fs->lock);
    return err;
}

static long ext2_readlink(struct vnode *vnode, char *buf, size_t len) {
    // A short target is in the inode itself
    struct ext2_inode *inode = get_inode(vnode);
    if (len > vnode->size) {
        len = vnode->size;
    }
    if (!has_blocks(vnode)) {
        if (len > sizeof(inode->block)) {
            return -EIO; // a damaged inode: no room for so much
        }
        memcpy(buf, inode->block, len);
        return len;
    }

    // A long one is in a block, as a file's data
    return ext2_read(vnode, buf, len, 0);
}

static int ext2_readdir(struct vnode *dir, uint64_t *pos,
                        struct vfs_dirent *out) {
    struct ext2_fs *fs = get_fs(dir);
    mutex_lock(&fs->lock);
    int got = read_next_entry(dir, pos, out);
    mutex_unlock(&fs->lock);
    return got;
}

static int ext2_lookup(struct vnode *dir, const char *name, size_t len,
                       uint64_t *ino) {
    struct ext2_fs *fs = get_fs(dir);
    mutex_lock(&fs->lock);
    int err = lookup_locked(dir, name, len, ino);
    mutex_unlock(&fs->lock);
    return err;
}

// A device's number, kept in i_block as Linux does: 8 bits of major and 8 of
// minor in block[0], or in block[1] 12 of major within 20 of minor.
static uint64_t get_rdev(const struct ext2_inode *inode) {
    if (inode->block[0]) {
        return inode->block[0] & 0xffff;
    }
    uint32_t packed = inode->block[1];
    uint32_t major = (packed >> 8) & 0xfff;
    uint32_t minor = (packed & 0xff) | ((packed >> 12) & ~0xffu);
    return (uint64_t)major << 8 | minor;
}

static int ext2_create(struct vnode *dir, const char *name, size_t len,
                       uint32_t mode, uint64_t rdev, uint32_t uid, uint32_t gid,
                       uint64_t *out) {
    // Make the inode, if the name is free
    struct ext2_fs *fs = get_fs(dir);
    struct ext2_inode inode;
    uint32_t ino;
    mutex_lock(&fs->lock);
    int err = check_name_is_free(dir, name, len);
    if (!err) {
        err = make_inode(fs, mode, 1, uid, gid, &ino, &inode);
    }

    // Write it and its name, or give it back
    if (!err) {
        if (S_ISCHR(mode) || S_ISBLK(mode)) {
            set_rdev(&inode, rdev);
        }
        err = write_new_inode(dir, name, len, ino, &inode);
        if (err) {
            undo_make_inode(fs, ino, &inode);
        } else {
            *out = ino;
        }
    }
    mutex_unlock(&fs->lock);
    return err;
}

// The target into the inode if it is short, else into a block.
static int write_target(struct ext2_fs *fs, struct ext2_inode *inode,
                        const char *target, size_t len) {
    inode->size = len;
    if (len < FAST_SYMLINK_MAX) {
        memcpy(inode->block, target, len);
        return 0;
    }
    int err = alloc_block(fs, inode, &inode->block[0]);
    return err ? err
               : write_bytes(fs, (struct block_pos){inode->block[0], 0}, target,
                             len);
}

static int ext2_symlink(struct vnode *dir, const char *name, size_t len,
                        const char *target, size_t target_len, uint32_t uid,
                        uint32_t gid) {
    struct ext2_fs *fs = get_fs(dir);
    if (target_len >= fs->block_size) {
        return -ENAMETOOLONG; // e2fsck's limit, as Linux keeps it
    }

    // Make the inode, if the name is free
    struct ext2_inode inode;
    uint32_t ino;
    mutex_lock(&fs->lock);
    int err = check_name_is_free(dir, name, len);
    if (!err) {
        err = make_inode(fs, S_IFLNK | 0777, 1, uid, gid, &ino, &inode);
    }

    // Write its target, then it and its name, or give it back
    if (!err) {
        err = write_target(fs, &inode, target, target_len);
        if (!err) {
            err = write_new_inode(dir, name, len, ino, &inode);
        }
        if (err) {
            undo_make_inode(fs, ino, &inode);
        }
    }
    mutex_unlock(&fs->lock);
    return err;
}

static int ext2_link(struct vnode *dir, const char *name, size_t len,
                     struct vnode *vnode) {
    struct ext2_fs *fs = get_fs(dir);
    mutex_lock(&fs->lock);
    int err = check_name_is_free(dir, name, len);
    if (!err) {
        err = add_entry(dir, name, len, vnode->ino,
                        mode_to_file_type(vnode->mode));
    }
    if (!err) {
        vnode->nlink++;
        err = sync_vnode(vnode);
    }
    mutex_unlock(&fs->lock);
    return err;
}

// Whether moved may go into new_dir, in place of victim if there is one.
static int check_can_move(struct vnode *old_dir, struct vnode *new_dir,
                          struct vnode *moved, struct vnode *victim) {
    if (victim) {
        return S_ISDIR(victim->mode) ? check_is_empty(victim) : 0;
    }
    bool is_new_child = S_ISDIR(moved->mode) && old_dir != new_dir;
    return is_new_child && new_dir->nlink >= DIR_LINK_MAX ? -EMLINK : 0;
}

// One more name for a file, or the name of a victim, which loses it.
static int give_name(struct vnode *dir, const char *name, size_t len,
                     struct vnode *moved, struct vnode *victim) {
    uint8_t type = mode_to_file_type(moved->mode);
    if (!victim) {
        return add_entry(dir, name, len, moved->ino, type);
    }
    int err = retarget_entry(dir, name, len, moved->ino, type);
    if (err) {
        return err;
    }
    if (S_ISDIR(victim->mode)) {
        victim->nlink = 0;
        dir->nlink--; // its ".." is gone
    } else {
        victim->nlink--;
    }
    return sync_vnode(victim);
}

static int rename_locked(struct vnode *old_dir, const char *old_name,
                         size_t old_len, struct vnode *new_dir,
                         const char *new_name, size_t new_len,
                         struct vnode *moved, struct vnode *victim) {
    // Give it the new name, then take the old one away
    int err = check_can_move(old_dir, new_dir, moved, victim);
    if (!err) {
        err = give_name(new_dir, new_name, new_len, moved, victim);
    }
    if (!err) {
        err = remove_entry(old_dir, old_name, old_len);
    }

    // A directory has a new parent
    if (!err && S_ISDIR(moved->mode) && old_dir != new_dir) {
        err = retarget_entry(moved, "..", 2, new_dir->ino, FT_DIR);
        old_dir->nlink--;
        new_dir->nlink++;
    }

    // Store all three
    if (!err) {
        struct vnode *changed[] = {old_dir, new_dir, moved};
        for (int i = 0; i < 3; i++) {
            int sync_err = sync_vnode(changed[i]);
            err = err ? err : sync_err;
        }
    }
    return err;
}

static int ext2_rename(struct vnode *old_dir, const char *old_name,
                       size_t old_len, struct vnode *new_dir,
                       const char *new_name, size_t new_len,
                       struct vnode *moved, struct vnode *victim) {
    struct ext2_fs *fs = get_fs(old_dir);
    mutex_lock(&fs->lock);
    int err = rename_locked(old_dir, old_name, old_len, new_dir, new_name,
                            new_len, moved, victim);
    mutex_unlock(&fs->lock);
    return err;
}

static int ext2_mkdir(struct vnode *dir, const char *name, size_t len,
                      uint32_t mode, uint32_t uid, uint32_t gid) {
    // Make the inode, if the name is free, and its parent may have one more
    struct ext2_fs *fs = get_fs(dir);
    struct ext2_inode inode;
    uint32_t ino;
    mutex_lock(&fs->lock);
    int err = check_name_is_free(dir, name, len);
    if (!err && dir->nlink >= DIR_LINK_MAX) {
        err = -EMLINK;
    }
    if (!err) {
        err = make_inode(fs, mode, 2, uid, gid, &ino, &inode);
    }

    // Write its block, it and its name, or give it back
    if (!err) {
        err = write_new_dir(dir, name, len, ino, &inode);
        if (err) {
            undo_make_inode(fs, ino, &inode);
        } else {
            dir->nlink++; // the new ".."
            err = sync_vnode(dir);
        }
    }
    mutex_unlock(&fs->lock);
    return err;
}

static int ext2_unlink(struct vnode *dir, const char *name, size_t len,
                       struct vnode *victim) {
    struct ext2_fs *fs = get_fs(dir);
    mutex_lock(&fs->lock);
    int err = remove_entry(dir, name, len);
    if (!err) {
        victim->nlink--;
        err = sync_vnode(victim);
    }
    mutex_unlock(&fs->lock);
    return err;
}

static int ext2_rmdir(struct vnode *dir, const char *name, size_t len,
                      struct vnode *victim) {
    struct ext2_fs *fs = get_fs(dir);
    mutex_lock(&fs->lock);
    int err = check_is_empty(victim);
    if (!err) {
        err = remove_entry(dir, name, len);
    }
    if (!err) {
        victim->nlink = 0;
        dir->nlink--; // its ".." is gone
        err = sync_vnode(victim);
    }
    if (!err) {
        err = sync_vnode(dir);
    }
    mutex_unlock(&fs->lock);
    return err;
}

static int ext2_setattr(struct vnode *vnode) {
    struct ext2_fs *fs = get_fs(vnode);
    mutex_lock(&fs->lock);
    int err = sync_vnode(vnode);
    mutex_unlock(&fs->lock);
    return err;
}

static int ext2_vget(struct fs *base, uint64_t ino, struct vnode *vnode) {
    // Read the inode
    struct ext2_fs *fs = (struct ext2_fs *)base;
    struct ext2_inode *inode = kmalloc(sizeof(*inode));
    if (!inode) {
        return -ENOMEM;
    }
    mutex_lock(&fs->lock);
    int err = read_inode(fs, ino, inode);
    mutex_unlock(&fs->lock);
    if (err) {
        kfree(inode);
        return err;
    }

    // Fill in the vnode from it
    vnode->mode = inode->mode;
    vnode->uid = inode->uid | (uint32_t)inode->uid_high << 16;
    vnode->gid = inode->gid | (uint32_t)inode->gid_high << 16;
    vnode->nlink = inode->links_count;
    vnode->size = get_file_size(fs, inode);
    vnode->priv = inode;
    if (S_ISCHR(vnode->mode) || S_ISBLK(vnode->mode)) {
        vnode->rdev = get_rdev(inode);
    }

    // And its times
    bool has_extra = has_extra_fields(fs, inode, TIMES_END);
    vnode->atime = decode_time(inode->atime, has_extra ? inode->atime_extra : 0,
                               &vnode->atime_ns);
    vnode->mtime = decode_time(inode->mtime, has_extra ? inode->mtime_extra : 0,
                               &vnode->mtime_ns);
    vnode->ctime = decode_time(inode->ctime, has_extra ? inode->ctime_extra : 0,
                               &vnode->ctime_ns);
    return 0;
}

// An inode with no name left: its blocks freed, then its number.
static void delete_inode(struct vnode *vnode) {
    struct ext2_fs *fs = get_fs(vnode);
    struct ext2_inode *inode = get_inode(vnode);
    mutex_lock(&fs->lock);
    truncate_locked(vnode, 0);

    // When it went. A number below the inodes' count would be taken for the
    // next one in a list of orphans, which the field is used for too
    uint32_t inodes_count = fs->super.inodes_count;
    inode->dtime =
        fs->super.wtime > inodes_count ? fs->super.wtime : inodes_count + 1;
    write_inode(fs, vnode->ino, inode);
    free_inode(fs, vnode->ino, S_ISDIR(vnode->mode));
    mutex_unlock(&fs->lock);
}

static void ext2_vput(struct vnode *vnode) {
    bool is_writable = vnode->fs->vops->write != nullptr;
    if (vnode->nlink == 0 && is_writable) {
        delete_inode(vnode);
    }
    kfree(get_inode(vnode));
}

static const struct vnode_ops ext2_vops_rw = {
    .lookup = ext2_lookup,
    .read = ext2_read,
    .readdir = ext2_readdir,
    .readlink = ext2_readlink,
    .write = ext2_write,
    .truncate = ext2_truncate,
    .create = ext2_create,
    .mkdir = ext2_mkdir,
    .symlink = ext2_symlink,
    .link = ext2_link,
    .unlink = ext2_unlink,
    .rmdir = ext2_rmdir,
    .rename = ext2_rename,
    .setattr = ext2_setattr,
};

static const struct vnode_ops ext2_vops_ro = {
    .lookup = ext2_lookup,
    .read = ext2_read,
    .readdir = ext2_readdir,
    .readlink = ext2_readlink,
};

static bool is_super_clean(const struct ext2_super *super) {
    return (super->state & STATE_VALID) && !(super->state & STATE_ERROR);
}

static void ext2_get_usage(struct fs *base, struct fs_usage *usage) {
    const struct ext2_super *super = &((struct ext2_fs *)base)->super;
    uint32_t free = super->free_blocks_count;
    uint32_t reserved = super->r_blocks_count; // for root alone
    *usage = (struct fs_usage){.magic = EXT2_MAGIC,
                               .bsize = ((struct ext2_fs *)base)->block_size,
                               .blocks = super->blocks_count,
                               .bfree = free,
                               .bavail = free > reserved ? free - reserved : 0,
                               .files = super->inodes_count,
                               .ffree = super->free_inodes_count};
}

// Clean as it goes down, if it was: a mount that finds it otherwise knows to be
// checked.
static void ext2_shutdown(struct fs *base) {
    struct ext2_fs *fs = (struct ext2_fs *)base;
    if (base->vops != &ext2_vops_rw) {
        return;
    }
    mutex_lock(&fs->lock);
    if (fs->was_clean) {
        fs->super.state |= STATE_VALID;
    }
    fs->super.wtime = encode_super_time(&fs->super.wtime_high);
    sync_super(fs);
    mutex_unlock(&fs->lock);
}

// Writable from now on: not clean until it is unmounted again.
static void mark_mounted(struct ext2_fs *fs) {
    struct ext2_super *super = &fs->super;
    bool is_clean = is_super_clean(super);
    fs->was_clean = is_clean;
    if (!is_clean) {
        printf("ext2: %s: not cleanly unmounted\n", fs->dev->name);
    }
    super->state &= ~STATE_VALID;
    super->mnt_count++;
    super->mtime = encode_super_time(&super->mtime_high);
    sync_super(fs);
    blk_sync(); // on the medium before any other change is
}

// Everything written already, as vfs_remount sees to.
static int ext2_remount(struct fs *base, bool read_only) {
    struct ext2_fs *fs = (struct ext2_fs *)base;
    if (!read_only && !fs->can_write) {
        return -EROFS;
    }
    bool is_read_only = base->vops != &ext2_vops_rw;
    if (read_only == is_read_only) {
        return 0;
    }
    if (read_only) {
        ext2_shutdown(base);
        base->vops = &ext2_vops_ro;
    } else {
        mutex_lock(&fs->lock);
        mark_mounted(fs);
        mutex_unlock(&fs->lock);
        base->vops = &ext2_vops_rw;
    }
    return 0;
}

static void ext2_destroy(struct fs *base) {
    struct ext2_fs *fs = (struct ext2_fs *)base;
    kfree(fs->groups);
    kfree(fs);
}

static const struct fs_ops ext2_ops = {.vget = ext2_vget,
                                       .vput = ext2_vput,
                                       .get_usage = ext2_get_usage,
                                       .shutdown = ext2_shutdown,
                                       .remount = ext2_remount,
                                       .destroy = ext2_destroy};

// --- mounting ----------------------------------------------------------------

int ext2_read_uuid(struct blkdev *dev, char out[37]) {
    // Read the superblock
    struct ext2_super super;
    if (read_super(dev, &super) != 0 || super.magic != EXT2_MAGIC) {
        return -1;
    }

    // Write the UUID as text: a dash before bytes 4, 6, 8 and 10
    static const char digits[] = "0123456789abcdef";
    char *pos = out;
    for (int i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            *pos++ = '-';
        }
        *pos++ = digits[super.uuid[i] >> 4];
        *pos++ = digits[super.uuid[i] & 15];
    }
    *pos = 0;
    return 0;
}

bool ext2_is_clean(struct blkdev *dev) {
    struct ext2_super super;
    if (read_super(dev, &super) != 0 || super.magic != EXT2_MAGIC) {
        return false;
    }
    bool is_clean = is_super_clean(&super);
    printf("ext2: sb->state = 0x%x, %s\n", super.state,
           is_clean ? "clean" : "not clean");
    return is_clean;
}

// Whether the superblock's sizes make sense, and fit the disk: they are divided
// by, and trusted.
static bool has_sane_sizes(const struct ext2_super *super,
                           const struct blkdev *dev) {
    if (super->log_block_size > 2) {
        return false; // blocks of more than 4096 bytes
    }
    uint32_t block_size = 1024u << super->log_block_size;
    uint32_t bits_per_block = block_size * 8; // a bitmap is one block
    bool is_power_of_2 = !(super->inode_size & (super->inode_size - 1));
    return super->inode_size >= OLD_INODE_SIZE &&
           super->inode_size <= block_size && is_power_of_2 &&
           super->blocks_per_group &&
           super->blocks_per_group <= bits_per_block &&
           super->inodes_per_group &&
           super->inodes_per_group <= bits_per_block &&
           super->first_data_block < super->blocks_count &&
           super->blocks_count <= dev->sectors / (block_size / SECTOR_SIZE);
}

// Whether it is an ext2 that we can read; if it is one that we cannot, says
// why.
static bool is_supported(const struct ext2_super *super,
                         const struct blkdev *dev) {
    if (super->magic != EXT2_MAGIC) {
        return false;
    }
    if (super->rev_level < 1 ||
        (super->feature_incompat & ~INCOMPAT_FILETYPE)) {
        printf("ext2: %s: unsupported features (rev %lu, incompat %lx)\n",
               dev->name, (unsigned long)super->rev_level,
               (unsigned long)super->feature_incompat);
        return false;
    }
    if (!has_sane_sizes(super, dev)) {
        printf("ext2: %s: a damaged superblock\n", dev->name);
        return false;
    }
    return true;
}

// The superblock and the group descriptors, read and checked.
static bool load(struct ext2_fs *fs) {
    struct ext2_super *super = &fs->super;
    if (read_super(fs->dev, super) != 0 || !is_supported(super, fs->dev)) {
        return false;
    }

    // Work out the sizes
    fs->block_size = 1024u << super->log_block_size;
    fs->inode_size = super->inode_size;
    fs->group_desc_block = super->first_data_block + 1;
    fs->group_count = (super->blocks_count - super->first_data_block - 1) /
                          super->blocks_per_group +
                      1;

    // Read the group descriptors
    fs->groups = kmalloc(fs->group_count * sizeof(struct ext2_group));
    return fs->groups && read_groups(fs) == 0;
}

struct fs *ext2_mount(struct blkdev *dev, bool read_only) {
    // Read it
    struct ext2_fs *fs = kmalloc(sizeof(*fs));
    if (!fs) {
        return nullptr;
    }
    memset(fs, 0, sizeof(*fs));
    fs->dev = dev;
    if (!load(fs)) {
        kfree(fs->groups);
        kfree(fs);
        return nullptr;
    }

    // Make the struct fs
    fs->can_write = !(fs->super.feature_ro_compat & ~RO_COMPAT_WRITABLE);
    bool is_writable = fs->can_write && !read_only;

    fs->base = (struct fs){
        .ops = &ext2_ops,
        .vops = is_writable ? &ext2_vops_rw : &ext2_vops_ro,
        .name = "ext2",
        .root_ino = EXT2_ROOT_INO,
        .blk = dev,
    };

    printf("ext2: %s: %lu blocks of %lu bytes, %lu groups, %s\n", dev->name,
           (unsigned long)fs->super.blocks_count, (unsigned long)fs->block_size,
           (unsigned long)fs->group_count,
           is_writable ? "read-write" : "read-only");
    if (is_writable) {
        mark_mounted(fs);
    }
    return &fs->base;
}
