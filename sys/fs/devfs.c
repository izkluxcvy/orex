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
#include <tty.h>
#include <uaccess.h>
#include <vfs.h>

#define ROOT_INO 1
#define PTS_INO  64
#define SHM_INO  65
#define PTY_INO  1000
#define BLK_INO  3000

#define DEV(major, minor) (((uint64_t)(major) << 8) | (minor))
#define SERIAL_INO        5
#define FB_INO            6

static long tty_file_read(struct file *f, void *buf, size_t n) {
    long r = tty_read(f->data, buf, n, f->flags & O_NONBLOCK);
    if (r > 0) {
        tty_used(f);
    }
    return r;
}

static long tty_file_write(struct file *f, const void *buf, size_t n) {
    return tty_write(f->data, buf, n, f->flags & O_NONBLOCK);
}

static long tty_file_ioctl(struct file *f, unsigned long req, void *arg) {
    return tty_ioctl(f->data, f, req, arg);
}

static int tty_file_poll(struct file *f) {
    struct tty *t = f->data;
    return tty_poll_locked(t) | (t->hungup || t->out_stopped ? 0 : POLLOUT);
}

static const struct file_ops tty_ops = {
    .read = tty_file_read,
    .write = tty_file_write,
    .ioctl = tty_file_ioctl,
    .poll = tty_file_poll,
};

static int open_tty(struct tty *t, int flags, struct file **out) {
    if (!(*out = file_create(&tty_ops, flags, t))) {
        return -ENOMEM;
    }
    tty_opened(t, flags);
    return 0;
}

struct file *vfs_console() {
    struct file *f = file_create(&tty_ops, O_RDWR, tty_console());
    struct vnode *root = vfs_root();
    if (f && vfs_lookup(root, "/dev/console", VFS_FOLLOW, &f->vnode) != 0) {
        f->vnode = nullptr;
    }
    vnode_put(root);
    return f;
}

static int console_open(int flags, struct file **out) {
    return open_tty(tty_console(), flags, out);
}

static int fb_open(int flags, struct file **out) {
    return open_tty(tty_fb(), flags, out);
}

static int serial_open(int flags, struct file **out) {
    struct tty *t = tty_serial();
    return t ? open_tty(t, flags, out) : -ENXIO;
}

static int ctty_open(int flags, struct file **out) {
    struct tty *t = curproc()->ctty;
    if (!t) {
        return -ENXIO;
    }
    if (t == tty_fb() || t == tty_serial()) {
        return open_tty(t, flags | O_NOCTTY, out);
    } else {
        return pty_open_slave(t->index, flags | O_NOCTTY, out);
    }
}

static long null_read(struct file *f, void *buf, size_t n) {
    (void)f, (void)buf, (void)n;
    return 0;
}

static long sink_write(struct file *f, const void *buf, size_t n) {
    (void)f, (void)buf;
    return (long)n;
}

static long full_write(struct file *f, const void *buf, size_t n) {
    (void)f, (void)buf, (void)n;
    return -ENOSPC;
}

static long fill_read(void *ubuf, size_t n, int random) {
    char chunk[256];
    size_t done = 0;
    if (!random) {
        memset(chunk, 0, sizeof(chunk));
    }
    while (done < n) {
        size_t k = n - done < sizeof(chunk) ? n - done : sizeof(chunk);
        if (random) {
            random_fill(chunk, k);
        }
        if (copy_to_user((char *)ubuf + done, chunk, k) != 0) {
            return done ? (long)done : -EFAULT;
        }
        done += k;
    }
    return (long)n;
}

static long zero_read(struct file *f, void *buf, size_t n) {
    (void)f;
    return fill_read(buf, n, 0);
}

static long random_read(struct file *f, void *buf, size_t n) {
    (void)f;
    return fill_read(buf, n, 1);
}

static long blocking_read(struct file *f, void *buf, size_t n) {
    int err = random_wait(f->flags & O_NONBLOCK);
    return err ? err : fill_read(buf, n, 1);
}

static int random_poll(struct file *f) {
    (void)f;
    return POLLOUT | (random_is_seeded() ? POLLIN : 0);
}

static long random_write(struct file *f, const void *buf, size_t n) {
    bool credit = f->data && curproc()->cred.euid == 0;
    uint8_t chunk[256];
    size_t done = 0;
    while (done < n) {
        size_t k = n - done < sizeof(chunk) ? n - done : sizeof(chunk);
        if (copy_from_user(chunk, (const uint8_t *)buf + done, k) != 0) {
            return done ? (long)done : -EFAULT;
        }
        random_add(chunk, k, credit ? (int)k * 8 : 0);
        done += k;
    }
    memset(chunk, 0, sizeof(chunk));
    return (long)done;
}

static long no_size(struct file *f) {
    (void)f;
    return 0;
}

static const struct file_ops null_ops = {
    .read = null_read, .write = sink_write, .size = no_size};
static const struct file_ops zero_ops = {
    .read = zero_read, .write = sink_write, .size = no_size};
static const struct file_ops full_ops = {
    .read = zero_read, .write = full_write, .size = no_size};
static const struct file_ops random_ops = {
    .read = blocking_read, .write = random_write, .poll = random_poll};
static const struct file_ops urandom_ops = {
    .read = random_read, .write = random_write, .poll = random_poll};

static int simple(const struct file_ops *ops, int flags, struct file **out) {
    return (*out = file_create(ops, flags, nullptr)) ? 0 : -ENOMEM;
}

static int null_open(int flags, struct file **out) {
    return simple(&null_ops, flags, out);
}
static int zero_open(int flags, struct file **out) {
    return simple(&zero_ops, flags, out);
}
static int full_open(int flags, struct file **out) {
    return simple(&full_ops, flags, out);
}
static int random_open(int flags, struct file **out) {
    return (*out = file_create(&random_ops, flags, (void *)1)) ? 0 : -ENOMEM;
}
static int urandom_open(int flags, struct file **out) {
    return simple(&urandom_ops, flags, out);
}

struct device {
    const char *name;
    uint32_t mode;
    uint32_t gid;
    uint64_t rdev;
    int (*open)(int flags, struct file **out);
};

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

#define NDEV (sizeof(devices) / sizeof(devices[0]))

static struct {
    bool set;
    uint32_t mode, uid, gid;
} changed[NDEV];

static const struct device *dev_of(uint64_t ino) {
    return ino >= 2 && ino - 2 < NDEV ? &devices[ino - 2] : nullptr;
}

static size_t length(const char *s) {
    size_t n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static int devfs_lookup(struct vnode *dir, const char *name, size_t len,
                        uint64_t *ino) {
    if (len == 2 && name[0] == '.' && name[1] == '.') {
        *ino = ROOT_INO;
        return 0;
    }
    if (dir->ino == PTS_INO) {
        int n = 0;
        for (size_t i = 0; i < len; i++) {
            if (name[i] < '0' || name[i] > '9' || n > PTY_MAX) {
                return -ENOENT;
            }
            n = n * 10 + (name[i] - '0');
        }
        if (!len || !pty_exists(n)) {
            return -ENOENT;
        }
        *ino = PTY_INO + (uint64_t)n;
        return 0;
    }
    if (len == 3 && memcmp(name, "pts", 3) == 0) {
        *ino = PTS_INO;
        return 0;
    }
    if (len == 3 && memcmp(name, "shm", 3) == 0 && dir->ino == ROOT_INO) {
        *ino = SHM_INO;
        return 0;
    }
    for (size_t i = 0; i < NDEV; i++) {
        if (length(devices[i].name) == len &&
            memcmp(devices[i].name, name, len) == 0) {
            *ino = i + 2;
            return 0;
        }
    }
    for (int i = 0; dir->ino == ROOT_INO && blk_at(i); i++) {
        const char *n = blk_at(i)->name;
        if (length(n) == len && memcmp(n, name, len) == 0) {
            *ino = BLK_INO + (uint64_t)i;
            return 0;
        }
    }
    return -ENOENT;
}

static void set_name(struct vfs_dirent *out, const char *s) {
    size_t n = length(s);
    memcpy(out->name, s, n + 1);
}

static int devfs_readdir(struct vnode *dir, uint64_t *pos,
                         struct vfs_dirent *out) {
    if (*pos < 2) {
        out->ino = *pos == 0 ? dir->ino : ROOT_INO;
        out->type = DT_DIR;
        set_name(out, *pos == 0 ? "." : "..");
        (*pos)++;
        return 1;
    }
    if (dir->ino == PTS_INO) {
        for (uint64_t i = *pos - 2; i < PTY_MAX; i++) {
            if (pty_exists(i)) {
                out->ino = PTY_INO + i;
                out->type = DT_CHR;
                char num[4];
                char *p = num + sizeof(num);
                *--p = 0;
                for (uint64_t v = i;; v /= 10) {
                    *--p = '0' + v % 10;
                    if (v < 10) {
                        break;
                    }
                }
                set_name(out, p);
                *pos = i + 3;
                return 1;
            }
        }
        return 0;
    }
    uint64_t i = *pos - 2;
    if (i < NDEV) {
        out->ino = i + 2;
        out->type = DT_CHR;
        set_name(out, devices[i].name);
    } else if (i == NDEV) {
        out->ino = PTS_INO;
        out->type = DT_DIR;
        set_name(out, "pts");
    } else if (i == NDEV + 1) {
        out->ino = SHM_INO;
        out->type = DT_DIR;
        set_name(out, "shm");
    } else if (blk_at((int)(i - NDEV - 2))) {
        out->ino = BLK_INO + (i - NDEV - 2);
        out->type = DT_BLK;
        set_name(out, blk_at((int)(i - NDEV - 2))->name);
    } else {
        return 0;
    }
    (*pos)++;
    return 1;
}

static uint64_t booted;

static int devfs_vget(struct fs *fs, uint64_t ino, struct vnode *vn) {
    (void)fs;
    vn->atime = vn->mtime = vn->ctime = booted;
    vn->nlink = 1;
    if (ino == ROOT_INO || ino == PTS_INO || ino == SHM_INO) {
        vn->mode = S_IFDIR | (ino == SHM_INO ? 01777 : 0755);
        ;
        vn->nlink = 2;
        return 0;
    }

    // Pty slave
    if (ino >= PTY_INO && ino < PTY_INO + PTY_MAX) {
        int n = ino - PTY_INO;
        if (!pty_exists(n)) {
            return -ENOENT;
        }
        uint32_t mode;
        pty_attr(n, &mode, &vn->uid, &vn->gid);
        vn->mode = S_IFCHR | mode;
        vn->rdev = DEV(136, n);
        return 0;
    }

    if (ino >= BLK_INO && blk_at((int)(ino - BLK_INO))) {
        struct blkdev *b = blk_at((int)(ino - BLK_INO));
        vn->mode = S_IFBLK | 0600;
        vn->rdev = DEV(b->whole ? 259 : 254, ino - BLK_INO);
        vn->size = b->sectors * 512;
        return 0;
    }
    const struct device *d = dev_of(ino);
    if (!d) {
        return -ENOENT;
    }
    vn->mode = d->mode;
    vn->gid = d->gid;
    vn->rdev = d->rdev;
    if (changed[d - devices].set) {
        vn->mode = (d->mode & S_IFMT) | changed[d - devices].mode;
        vn->uid = changed[d - devices].uid;
        vn->gid = changed[d - devices].gid;
    }
    return 0;
}

static const struct fs_ops devfs_ops;

struct blkdev *devfs_blkdev(struct vnode *vn) {
    return vn->fs->ops == &devfs_ops && vn->ino >= BLK_INO
               ? blk_at((int)(vn->ino - BLK_INO))
               : nullptr;
}

int devfs_open(struct vnode *vn, int flags, struct file **out) {
    int err;
    if (vn->ino >= PTY_INO && vn->ino < PTY_INO + PTY_MAX) {
        err = pty_open_slave(vn->ino - PTY_INO, flags, out);
    } else if (vn->ino >= BLK_INO) {
        struct blkdev *b = blk_at((int)(vn->ino - BLK_INO));
        err = b ? blk_open(b, flags, out) : -ENOENT;
    } else {
        const struct device *d = dev_of(vn->ino);
        err = d ? d->open(flags, out) : -ENOENT;
    }
    if (err) {
        return err;
    }
    uint64_t real = vn->ino;
    if (dev_of(vn->ino) && dev_of(vn->ino)->open == ctty_open) {
        struct tty *t = curproc()->ctty;
        real = t == tty_fb()       ? FB_INO
               : t == tty_serial() ? SERIAL_INO
                                   : PTY_INO + (uint64_t)t->index;
    }
    if (real == vn->ino) {
        (*out)->vnode = vnode_ref(vn);
    } else if (vnode_get(vn->fs, real, &(*out)->vnode) != 0) {
        (*out)->vnode = nullptr;
    }
    return 0;
}

static int devfs_setattr(struct vnode *vn) {
    if (vn->ino >= PTY_INO && vn->ino < PTY_INO + PTY_MAX) {
        pty_set_attr(vn->ino - PTY_INO, vn->mode & 07777, vn->uid, vn->gid);
        return 0;
    }
    const struct device *d = dev_of(vn->ino);
    if (d) {
        changed[d - devices].set = true;
        changed[d - devices].mode = vn->mode & 07777;
        changed[d - devices].uid = vn->uid;
        changed[d - devices].gid = vn->gid;
        return 0;
    }
    vn->uid = vn->gid = 0;
    devfs_vget(vn->fs, vn->ino, vn);
    return -EPERM;
}

static const struct vnode_ops devfs_vops = {
    .lookup = devfs_lookup,
    .readdir = devfs_readdir,
    .setattr = devfs_setattr,
};

static void devfs_usage(struct fs *fs, struct fs_usage *u) {
    (void)fs;
    *u = (struct fs_usage){.magic = 0x1373, .bsize = 4096};
}

static const struct fs_ops devfs_ops = {
    .vget = devfs_vget, .open = devfs_open, .usage = devfs_usage};

struct fs *devfs_create() {
    struct fs *fs = kmalloc(sizeof(*fs));
    booted = (uint64_t)(time_get_real() / NSEC);
    if (fs) {
        *fs = (struct fs){.ops = &devfs_ops,
                          .vops = &devfs_vops,
                          .name = "devfs",
                          .root_ino = ROOT_INO};
    }
    return fs;
}
