#include <stddef.h>
#include <stdint.h>

#include <blk.h>
#include <devfs.h>
#include <errno.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memcmp.h>
#include <memcpy.h>
#include <memset.h>
#include <proc.h>
#include <pty.h>
#include <random.h>
#include <signal.h>
#include <tty.h>
#include <uaccess.h>
#include <vfs.h>

// Inodes: 1 is /dev, 2 on the fixed devices, then /dev/pts and its ptys.
#define ROOT_INO 1
// the first of the fixed devices, in the order of their table
#define DEVICE_INO 2
#define PTS_INO    64
#define SHM_INO    65 // where a tmpfs goes, for shm_open
#define PTY_INO    1000
#define BLK_INO    3000 // then each disk and partition, by its place among them

#define DEV(major, minor) (((uint64_t)(major) << 8) | (minor))
// ttyS0's and tty0's, by their places among the devices
#define SERIAL_INO 5
#define FB_INO     6

// --- terminals ---------------------------------------------------------------

static long tty_file_read(struct file *file, void *buf, size_t size) {
    long got = tty_read(file->data, buf, size, file->flags & O_NONBLOCK);
    if (got > 0) {
        tty_update_atime(file);
    }
    return got;
}

static long tty_file_write(struct file *file, const void *buf, size_t size) {
    return tty_write(file->data, buf, size, file->flags & O_NONBLOCK);
}

static long tty_file_ioctl(struct file *file, unsigned long request,
                           void *arg) {
    return tty_ioctl(file->data, file, request, arg);
}

static int tty_file_poll(struct file *file) {
    struct tty *tty = file->data;
    return tty_poll_locked(tty) |
           (tty->hung_up || tty->output_stopped ? 0 : POLLOUT);
}

static const struct file_ops tty_ops = {
    .read = tty_file_read,
    .write = tty_file_write,
    .ioctl = tty_file_ioctl,
    .poll = tty_file_poll,
};

static int open_tty(struct tty *tty, int flags, struct file **out) {
    if (!(*out = file_create(&tty_ops, flags, tty))) {
        return -ENOMEM;
    }
    tty_finish_open(tty, flags);
    return 0;
}

struct file *vfs_open_console() {
    struct file *file = file_create(&tty_ops, O_RDWR, tty_get_console());
    struct vnode *root = vfs_get_root();
    if (file &&
        vfs_lookup(root, "/dev/console", VFS_FOLLOW, &file->vnode) != 0) {
        // no /dev yet: a file with no node, as fstat can do without
        file->vnode = nullptr;
    }
    vnode_put(root);
    return file;
}

static int console_open(int flags, struct file **out) {
    return open_tty(tty_get_console(), flags, out);
}

static int fb_open(int flags, struct file **out) {
    return open_tty(tty_get_fb(), flags, out);
}

static int serial_open(int flags, struct file **out) {
    struct tty *tty = tty_get_serial();
    return tty ? open_tty(tty, flags, out) : -ENXIO;
}

// The caller's own terminal, whichever it is.
static int ctty_open(int flags, struct file **out) {
    struct tty *tty = curproc()->ctty;
    if (!tty) {
        return -ENXIO;
    }
    return tty == tty_get_fb() || tty == tty_get_serial()
               ? open_tty(tty, flags | O_NOCTTY, out)
               : pty_open_slave(tty->index, flags | O_NOCTTY, out);
}

// --- the rest ----------------------------------------------------------------

static long null_read(struct file *file, void *buf, size_t size) {
    (void)file, (void)buf, (void)size;
    return 0;
}

static long discard_write(struct file *file, const void *buf, size_t size) {
    (void)file, (void)buf;
    return size;
}

static long full_write(struct file *file, const void *buf, size_t size) {
    (void)file, (void)buf, (void)size;
    return -ENOSPC;
}

// Chunks of zeros or of random bytes, out to the user's buffer.
static long fill_read(void *user_buf, size_t size, bool random) {
    char chunk[256];
    size_t done = 0;
    if (!random) {
        memset(chunk, 0, sizeof(chunk));
    }

    // Copy a chunk at a time: zeros, or random bytes
    while (done < size) {
        size_t chunk_size =
            size - done < sizeof(chunk) ? size - done : sizeof(chunk);
        if (random) {
            random_fill(chunk, chunk_size);
        }
        if (copy_to_user((char *)user_buf + done, chunk, chunk_size) != 0) {
            return done ? (long)done : -EFAULT;
        }
        done += chunk_size;
        if (done < size && signal_is_pending()) {
            break;
        }
    }
    return done;
}

static long zero_read(struct file *file, void *buf, size_t size) {
    (void)file;
    return fill_read(buf, size, false);
}

static long random_read(struct file *file, void *buf, size_t size) {
    (void)file;
    return fill_read(buf, size, true);
}

// /dev/random waits for the pool to be seeded; /dev/urandom never does.
static long seeded_read(struct file *file, void *buf, size_t size) {
    int err = random_wait_for_seed(file->flags & O_NONBLOCK);
    return err ? err : fill_read(buf, size, true);
}

static int random_poll(struct file *file) {
    (void)file;
    return POLLOUT | (random_is_seeded() ? POLLIN : 0);
}

// Into the pool; root's writes to /dev/random, the saved seed, are credited as
// entropy.
static long random_write(struct file *file, const void *buf, size_t size) {
    bool is_credited = file->data && curproc()->cred.euid == 0;
    uint8_t chunk[256];
    size_t done = 0;
    while (done < size) {
        size_t chunk_size =
            size - done < sizeof chunk ? size - done : sizeof chunk;
        if (copy_from_user(chunk, (const uint8_t *)buf + done, chunk_size) !=
            0) {
            return done ? (long)done : -EFAULT;
        }
        random_add(chunk, chunk_size, is_credited ? (int)chunk_size * 8 : 0);
        done += chunk_size;
    }
    memset(chunk, 0, sizeof chunk);
    return done;
}

// Seekable, as on Linux, and always empty: lseek succeeds and says 0.
static long get_zero_size(struct file *file) {
    (void)file;
    return 0;
}

static const struct file_ops null_ops = {
    .read = null_read, .write = discard_write, .size = get_zero_size};
static const struct file_ops zero_ops = {
    .read = zero_read, .write = discard_write, .size = get_zero_size};
static const struct file_ops full_ops = {
    .read = zero_read, .write = full_write, .size = get_zero_size};
static const struct file_ops random_ops = {
    .read = seeded_read, .write = random_write, .poll = random_poll};
static const struct file_ops urandom_ops = {
    .read = random_read, .write = random_write, .poll = random_poll};

static int open_simple(const struct file_ops *ops, int flags,
                       struct file **out) {
    return (*out = file_create(ops, flags, nullptr)) ? 0 : -ENOMEM;
}

static int null_open(int flags, struct file **out) {
    return open_simple(&null_ops, flags, out);
}
static int zero_open(int flags, struct file **out) {
    return open_simple(&zero_ops, flags, out);
}
static int full_open(int flags, struct file **out) {
    return open_simple(&full_ops, flags, out);
}
static int random_open(int flags, struct file **out) {
    return (*out = file_create(&random_ops, flags, (void *)1)) ? 0 : -ENOMEM;
}

static int urandom_open(int flags, struct file **out) {
    return open_simple(&urandom_ops, flags, out);
}

struct device {
    const char *name;
    uint32_t mode;
    uint32_t gid;
    uint64_t rdev;
    int (*open)(int flags, struct file **out);
};

// Linux's numbers, so st_rdev reads as it would there.
static const struct device devices[] = {
    {"console", S_IFCHR | 0620, 5, DEV(5, 1), console_open},
    {"tty", S_IFCHR | 0666, 5, DEV(5, 0), ctty_open},
    {"ptmx", S_IFCHR | 0666, 5, DEV(5, 2), pty_open_master},
    {"ttyS0", S_IFCHR | 0620, 5, DEV(4, 64), serial_open},
    {"tty0", S_IFCHR | 0620, 5, DEV(4, 0), fb_open},
    {"null", S_IFCHR | 0666, 0, DEV(1, 3), null_open},
    {"zero", S_IFCHR | 0666, 0, DEV(1, 5), zero_open},
    {"full", S_IFCHR | 0666, 0, DEV(1, 7), full_open},
    {"random", S_IFCHR | 0666, 0, DEV(1, 8), random_open},
    {"urandom", S_IFCHR | 0666, 0, DEV(1, 9), urandom_open},
};

#define DEVICE_COUNT (sizeof(devices) / sizeof(devices[0]))

// What chmod and chown made of each device, until the next boot.
static struct changed_attr {
    bool is_set;
    uint32_t mode, uid, gid;
} changed_attrs[DEVICE_COUNT];

static const struct device *get_device(uint64_t ino) {
    return ino >= DEVICE_INO && ino - DEVICE_INO < DEVICE_COUNT
               ? &devices[ino - DEVICE_INO]
               : nullptr;
}

static size_t get_length(const char *text) {
    size_t len = 0;
    while (text[len]) {
        len++;
    }
    return len;
}

static bool is_named(const char *own_name, const char *name, size_t len) {
    return get_length(own_name) == len && memcmp(own_name, name, len) == 0;
}

// /dev/pts/N: its number, or -1.
static int parse_pty_index(const char *name, size_t len) {
    int index = 0;
    for (size_t i = 0; i < len; i++) {
        if (name[i] < '0' || name[i] > '9' || index > PTY_MAX) {
            return -1;
        }
        index = index * 10 + (name[i] - '0');
    }
    return len ? index : -1;
}

static int devfs_lookup(struct vnode *dir, const char *name, size_t len,
                        uint64_t *ino) {
    if (is_named("..", name, len)) {
        *ino = ROOT_INO;
        return 0;
    }

    // /dev/pts: the ptys there are
    if (dir->ino == PTS_INO) {
        int index = parse_pty_index(name, len);
        if (index < 0 || !pty_exists(index)) {
            return -ENOENT;
        }
        *ino = PTY_INO + (uint64_t)index;
        return 0;
    }

    // /dev: its directories
    if (is_named("pts", name, len)) {
        *ino = PTS_INO;
        return 0;
    }
    if (is_named("shm", name, len) && dir->ino == ROOT_INO) {
        *ino = SHM_INO;
        return 0;
    }

    // The fixed devices, then the disks
    for (size_t i = 0; i < DEVICE_COUNT; i++) {
        if (is_named(devices[i].name, name, len)) {
            *ino = DEVICE_INO + i;
            return 0;
        }
    }
    for (int i = 0; dir->ino == ROOT_INO && blk_get_device(i); i++) {
        if (is_named(blk_get_device(i)->name, name, len)) {
            *ino = BLK_INO + (uint64_t)i;
            return 0;
        }
    }
    return -ENOENT;
}

static void fill_dirent(struct vfs_dirent *out, uint64_t ino, uint8_t type,
                        const char *name) {
    out->ino = ino;
    out->type = type;
    memcpy(out->name, name, get_length(name) + 1);
}

// The next of /dev/pts, from position *pos on.
static int read_pts(uint64_t *pos, struct vfs_dirent *out) {
    for (uint64_t index = *pos - 2; index < PTY_MAX; index++) {
        if (!pty_exists(index)) {
            continue;
        }

        // Its number in decimal, from the last digit back
        char digits[4];
        char *first = digits + sizeof(digits) - 1;
        *first = '\0';
        uint64_t rest = index;
        do {
            *--first = '0' + rest % 10;
            rest /= 10;
        } while (rest);
        fill_dirent(out, PTY_INO + index, DT_CHR, first);
        *pos = index + 3;
        return 1;
    }
    return 0;
}

// Positions: . and .., then the fixed devices, pts and shm, then the disks.
static int devfs_readdir(struct vnode *dir, uint64_t *pos,
                         struct vfs_dirent *out) {
    if (*pos < 2) {
        fill_dirent(out, *pos == 0 ? dir->ino : ROOT_INO, DT_DIR,
                    *pos == 0 ? "." : "..");
        (*pos)++;
        return 1;
    }
    if (dir->ino == PTS_INO) {
        return read_pts(pos, out);
    }
    uint64_t i = *pos - 2;
    if (i < DEVICE_COUNT) {
        fill_dirent(out, DEVICE_INO + i, DT_CHR, devices[i].name);
    } else if (i == DEVICE_COUNT) {
        fill_dirent(out, PTS_INO, DT_DIR, "pts");
    } else if (i == DEVICE_COUNT + 1) {
        fill_dirent(out, SHM_INO, DT_DIR, "shm");
    } else if (blk_get_device(i - DEVICE_COUNT - 2)) {
        uint64_t disk = i - DEVICE_COUNT - 2;
        fill_dirent(out, BLK_INO + disk, DT_BLK, blk_get_device(disk)->name);
    } else {
        return 0;
    }
    (*pos)++;
    return 1;
}

static bool is_pty(uint64_t ino) {
    return ino >= PTY_INO && ino < PTY_INO + PTY_MAX;
}

static uint64_t boot_time; // when devfs came up: the times of every node

static int devfs_vget(struct fs *fs, uint64_t ino, struct vnode *vnode) {
    (void)fs;
    vnode->atime = vnode->mtime = vnode->ctime = boot_time;
    vnode->nlink = 1;

    // The root, and the directories in it
    if (ino == ROOT_INO || ino == PTS_INO || ino == SHM_INO) {
        vnode->mode = S_IFDIR | (ino == SHM_INO ? 01777 : 0755);
        vnode->nlink = 2;
        return 0;
    }

    // A pty's slave side
    if (is_pty(ino)) {
        int index = ino - PTY_INO;
        if (!pty_exists(index)) {
            return -ENOENT;
        }
        uint32_t mode;
        // the owner's, as devpts makes them
        pty_get_attr(index, &mode, &vnode->uid, &vnode->gid);
        vnode->mode = S_IFCHR | mode;
        vnode->rdev = DEV(136, index);
        return 0;
    }

    // A disk
    if (ino >= BLK_INO && blk_get_device(ino - BLK_INO)) {
        struct blkdev *disk = blk_get_device(ino - BLK_INO);
        vnode->mode = S_IFBLK | 0600;
        vnode->rdev = DEV(disk->parent_disk ? 259 : 254, ino - BLK_INO);
        vnode->size = disk->sectors * 512;
        return 0;
    }

    // Else look up one of the fixed devices
    const struct device *device = get_device(ino);
    if (!device) {
        return -ENOENT;
    }
    vnode->mode = device->mode;
    vnode->gid = device->gid;
    vnode->rdev = device->rdev;
    const struct changed_attr *changed = &changed_attrs[device - devices];
    if (changed->is_set) {
        vnode->mode = (device->mode & S_IFMT) | changed->mode;
        vnode->uid = changed->uid;
        vnode->gid = changed->gid;
    }
    return 0;
}

static const struct fs_ops devfs_ops;

struct blkdev *devfs_get_blkdev(struct vnode *vnode) {
    return vnode->fs->ops == &devfs_ops && vnode->ino >= BLK_INO
               ? blk_get_device(vnode->ino - BLK_INO)
               : nullptr;
}

static int open_node(struct vnode *vnode, int flags, struct file **out) {
    if (is_pty(vnode->ino)) {
        return pty_open_slave(vnode->ino - PTY_INO, flags, out);
    }
    if (vnode->ino >= BLK_INO) {
        struct blkdev *disk = blk_get_device(vnode->ino - BLK_INO);
        return disk ? blk_open(disk, flags, out) : -ENOENT;
    }
    const struct device *device = get_device(vnode->ino);
    return device ? device->open(flags, out) : -ENOENT;
}

// The node an open file is of: for /dev/tty, the terminal's own.
static uint64_t get_real_ino(struct vnode *vnode) {
    const struct device *device = get_device(vnode->ino);
    if (!device || device->open != ctty_open) {
        return vnode->ino;
    }
    struct tty *tty = curproc()->ctty;
    return tty == tty_get_fb()       ? FB_INO
           : tty == tty_get_serial() ? SERIAL_INO
                                     : PTY_INO + (uint64_t)tty->index;
}

int devfs_open(struct vnode *vnode, int flags, struct file **out) {
    int err = open_node(vnode, flags, out);
    if (err) {
        return err;
    }
    uint64_t real_ino = get_real_ino(vnode);
    if (real_ino == vnode->ino) {
        (*out)->vnode = vnode_ref(vnode);
    } else if (vnode_get(vnode->fs, real_ino, &(*out)->vnode) != 0) {
        (*out)->vnode = nullptr;
    }
    return 0;
}

// chmod and chown: kept for a pty and a device, as login and mesg make them;
// not for a directory or a disk.
static int devfs_setattr(struct vnode *vnode) {
    if (is_pty(vnode->ino)) {
        pty_set_attr(vnode->ino - PTY_INO, vnode->mode & 07777, vnode->uid,
                     vnode->gid);
        return 0;
    }
    const struct device *device = get_device(vnode->ino);
    if (device) {
        changed_attrs[device - devices] =
            (struct changed_attr){.is_set = true,
                                  .mode = vnode->mode & 07777,
                                  .uid = vnode->uid,
                                  .gid = vnode->gid};
        return 0;
    }
    vnode->uid = vnode->gid = 0;
    devfs_vget(vnode->fs, vnode->ino, vnode); // what the caller changed, undone
    return -EPERM;
}

static const struct vnode_ops devfs_vops = {
    .lookup = devfs_lookup,
    .readdir = devfs_readdir,
    .setattr = devfs_setattr,
};

static void devfs_get_usage(struct fs *fs, struct fs_usage *usage) {
    (void)fs;
    *usage = (struct fs_usage){.magic = 0x1373, .bsize = 4096}; // Linux's devfs
}

static void devfs_destroy(struct fs *fs) { kfree(fs); }

static const struct fs_ops devfs_ops = {.vget = devfs_vget,
                                        .open = devfs_open,
                                        .get_usage = devfs_get_usage,
                                        .destroy = devfs_destroy};

struct fs *devfs_create() {
    struct fs *fs = kmalloc(sizeof(*fs));
    boot_time = time_get_real() / NSEC;
    if (fs) {
        *fs = (struct fs){.ops = &devfs_ops,
                          .vops = &devfs_vops,
                          .name = "devfs",
                          .root_ino = ROOT_INO};
    }
    return fs;
}
