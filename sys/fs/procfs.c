#include <stddef.h>
#include <stdint.h>

#include <blk.h>
#include <cmdline.h>
#include <errno.h>
#include <kbuf.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memcmp.h>
#include <memcpy.h>
#include <panic.h>
#include <proc.h>
#include <procfs.h>
#include <sched.h>
#include <spinlock.h>
#include <thread.h>
#include <tty.h>
#include <uaccess.h>
#include <vfs.h>
#include <vm.h>

#include "../mm/pmm.h"
#include "pmap.h"

enum {
    ROOT_INO = 1,
    MOUNTS_INO,
    SYSVIPC_INO,
    SHM_INO,
    SEM_INO,
    MSG_INO,
    SELF_INO,
    MEMINFO_INO,
    NET_INO,
    NETDEV_INO,
    NETROUTE_INO,
    NETARP_INO,
    CMDLINE_INO,
    PARTS_INO,
    SYSRQ_INO
};
enum { P_DIR, P_STATUS, P_CMDLINE, P_FDS };
#define PID_INO(pid, kind) (((uint64_t)(pid) << 4) | (kind))
#define FILE_MAX           16384

static const char *const pid_files[] = {
    [P_STATUS] = "status", [P_CMDLINE] = "cmdline", [P_FDS] = "fds"};
static const char *const ipc_files[] = {"shm", "sem", "msg"};
static const char *const net_files[] = {"dev", "route", "arp"}; // NETDEV_INO on

static size_t length(const char *s) {
    size_t n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static bool parse_pid(const char *name, size_t len, pid_t *pid) {
    int64_t v = 0;
    for (size_t i = 0; i < len; i++) {
        if (name[i] < '0' || name[i] > '9' || v > 100'000'000) {
            return false;
        }
        v = v * 10 + (name[i] - '0');
    }
    *pid = v;
    return len > 0 && v > 0;
}

static int procfs_lookup(struct vnode *dir, const char *name, size_t len,
                         uint64_t *ino) {
    // ..
    if (len == 2 && name[0] == '.' && name[1] == '.') {
        *ino = ROOT_INO;
        return 0;
    }

    // In /proc/sysvipc
    if (dir->ino == SYSVIPC_INO) {
        for (int k = 0; k < 3; k++) {
            if (len == 3 && !memcmp(name, ipc_files[k], 3)) {
                *ino = SHM_INO + (uint64_t)k;
                return 0;
            }
        }
        return -ENOENT;
    }

    // In /proc/net
    if (dir->ino == NET_INO) {
        for (int k = 0; k < 3; k++) {
            if (len == length(net_files[k]) &&
                !memcmp(name, net_files[k], len)) {
                *ino = NETDEV_INO + (uint64_t)k;
                return 0;
            }
        }
        return -ENOENT;
    }

    // In /proc/<pid>
    if (dir->ino != ROOT_INO) {
        for (int k = P_STATUS; k <= P_FDS; k++) {
            if (len == length(pid_files[k]) &&
                !memcmp(name, pid_files[k], len)) {
                *ino = (dir->ino & ~(uint64_t)15) | (uint64_t)k;
                return 0;
            }
        }
        return -ENOENT;
    }

    // In /proc
    static const struct {
        const char *name;
        uint64_t ino;
    } fixed[] = {{"mounts", MOUNTS_INO},    {"sysvipc", SYSVIPC_INO},
                 {"self", SELF_INO},        {"meminfo", MEMINFO_INO},
                 {"net", NET_INO},          {"cmdline", CMDLINE_INO},
                 {"partitions", PARTS_INO}, {"sysrq-trigger", SYSRQ_INO}};
    for (size_t i = 0; i < sizeof(fixed) / sizeof(fixed[0]); i++) {
        if (len == length(fixed[i].name) && !memcmp(name, fixed[i].name, len)) {
            *ino = fixed[i].ino;
            return 0;
        }
    }

    // Or pid
    pid_t pid;
    if (!parse_pid(name, len, &pid)) {
        return -ENOENT;
    }
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    bool have = proc_find_locked(pid) != nullptr;
    spin_unlock_irqrestore(&sched_lock, fl);
    if (!have) {
        return -ENOENT;
    }
    *ino = PID_INO(pid, P_DIR);
    return 0;
}

static void entry(struct vfs_dirent *out, uint64_t ino, uint8_t type,
                  const char *name) {
    out->ino = ino;
    out->type = type;
    memcpy(out->name, name, length(name) + 1);
}

static int procfs_readdir(struct vnode *dir, uint64_t *pos,
                          struct vfs_dirent *out) {
    // Give . and .. first
    if (*pos < 2) {
        entry(out, *pos == 0 ? dir->ino : ROOT_INO, DT_DIR,
              *pos == 0 ? "." : "..");
        (*pos)++;
        return 1;
    }

    // Then the directory's own entries
    uint64_t i = *pos - 2;
    if (dir->ino == SYSVIPC_INO) {
        if (i >= 3) {
            return 0;
        }
        entry(out, SHM_INO + i, DT_REG, ipc_files[i]);
    } else if (dir->ino == NET_INO) {
        if (i >= 3) {
            return 0;
        }
        entry(out, NETDEV_INO + i, DT_REG, net_files[i]);
    } else if (dir->ino != ROOT_INO) {
        if (i >= 3) {
            return 0;
        }
        entry(out, (dir->ino & ~(uint64_t)15) | (i + 1), DT_REG,
              pid_files[i + 1]);
    } else if (i == 0) {
        entry(out, MOUNTS_INO, DT_REG, "mounts");
    } else if (i == 1) {
        entry(out, SYSVIPC_INO, DT_DIR, "sysvipc");
    } else if (i == 2) {
        entry(out, SELF_INO, DT_LNK, "self");
    } else if (i == 3) {
        entry(out, MEMINFO_INO, DT_REG, "meminfo");
    } else if (i == 4) {
        entry(out, NET_INO, DT_DIR, "net");
    } else if (i == 5) {
        entry(out, CMDLINE_INO, DT_REG, "cmdline");
    } else if (i == 6) {
        entry(out, PARTS_INO, DT_REG, "partitions");
    } else if (i == 7) {
        entry(out, SYSRQ_INO, DT_CHR, "sysrq-trigger");
    } else { // the processes, the (i-8)th of the list
        uint64_t fl = spin_lock_irqsave(&sched_lock);
        struct proc *p = proc_list;
        for (uint64_t k = 8; p && k < i; k++) {
            p = p->all_next;
        }
        pid_t pid = p ? p->pid : 0;
        spin_unlock_irqrestore(&sched_lock, fl);
        if (!p) {
            return 0;
        }
        char num[16], *s = num + sizeof num;
        *--s = 0;
        for (pid_t v = pid;; v /= 10) {
            *--s = '0' + v % 10;
            if (v < 10) {
                break;
            }
        }
        entry(out, PID_INO(pid, P_DIR), DT_DIR, s);
    }
    (*pos)++;
    return 1;
}

static char state_of(const struct proc *p) {
    if (p->state == PROC_ZOMBIE) {
        return 'Z';
    }
    if (p->stopped) {
        return 'T';
    }
    for (const struct thread *t = p->threads; t; t = t->proc_next) {
        if (t->state == THREAD_RUNNING || t->state == THREAD_READY) {
            return 'R';
        }
    }
    return 'S';
}

static void report_status(struct kbuf *b, const struct proc *p) {
    // Write the names and numbers
    kb_puts(b, "name "), kb_text(b, p->name, ' '), kb_putc(b, '\n');
    kb_puts(b, "state "), kb_putc(b, state_of(p)), kb_putc(b, '\n');
    kb_field(b, "pid", p->pid);
    kb_field(b, "ppid", p->parent ? p->parent->pid : 0);
    kb_field(b, "pgid", p->pgid);
    kb_field(b, "sid", p->sid);
    kb_field(b, "uid", p->cred.ruid), kb_field(b, "euid", p->cred.euid);
    kb_field(b, "gid", p->cred.rgid), kb_field(b, "egid", p->cred.egid);

    // Write the terminal
    kb_puts(b, "tty ");
    if (!p->ctty) {
        kb_putc(b, '-');
    } else if (p->ctty == tty_fb()) {
        kb_puts(b, "console");
    } else if (p->ctty == tty_serial()) {
        kb_puts(b, "ttyS0");
    } else {
        kb_puts(b, "pts/"), kb_num(b, p->ctty->index);
    }
    kb_putc(b, '\n');

    // Write the times and sizes
    kb_field(b, "nice", p->nice);
    kb_field(b, "threads", p->nthreads);
    kb_field(b, "cpu_ms", time_proc_cpu(p) / 1000000);
    kb_field(b, "start", p->start_time);
    uint64_t vsize = 0;
    for (const struct vm_area *a = p->vm ? p->vm->areas : nullptr; a;
         a = a->next) {
        vsize += a->end - a->start;
    }
    kb_field(b, "vsize", vsize);
    kb_field(b, "rss", p->vm ? p->vm->pmap->resident * (int64_t)PAGE_SIZE : 0);
    // Each thread: its id, R running, r ready, S asleep, and where it sleeps.
    for (const struct thread *t = p->threads; t; t = t->proc_next) {
        kb_puts(b, "thread "), kb_unum(b, t->utid), kb_putc(b, ' ');
        kb_putc(b, t->state == THREAD_RUNNING ? 'R'
                   : t->state == THREAD_READY ? 'r'
                                              : 'S');
        kb_puts(b, " "), kb_hex(b, t->wchan);
        kb_puts(b, " "), kb_hex(b, t->sig.pending), kb_puts(b, " "),
            kb_hex(b, t->sig.blocked);
        kb_putc(b, '\n');
    }
}

static void report_fds(struct kbuf *b, struct proc *p) {
    // List each descriptor's device and inode
    uint64_t fl =
        spin_lock_irqsave(&p->files_lock); // as close and chdir change them
    for (int fd = 0; fd < PROC_FD_MAX; fd++) {
        const struct file *f = p->fds[fd];
        if (!f) {
            continue;
        }
        kb_num(b, fd), kb_putc(b, ' ');
        if (f->vnode) {
            kb_unum(b, f->vnode->fs->dev), kb_putc(b, ' '),
                kb_unum(b, f->vnode->ino);
        } else {
            kb_puts(b, "- -"); // a pipe or a socket: no node to be found by
        }
        kb_putc(b, '\n');
    }

    // Write the working directory
    if (p->cwd) {
        kb_puts(b, "cwd "), kb_unum(b, p->cwd->fs->dev), kb_putc(b, ' '),
            kb_unum(b, p->cwd->ino);
        kb_putc(b, '\n');
    }
    spin_unlock_irqrestore(&p->files_lock, fl);

    // List the mapped files
    for (const struct vm_area *a = p->vm ? p->vm->areas : nullptr; a;
         a = a->next) {
        if (a->vn) {
            kb_puts(b, "map "), kb_unum(b, a->vn->fs->dev), kb_putc(b, ' '),
                kb_unum(b, a->vn->ino);
            kb_putc(b, '\n');
        }
    }
}

static long procfs_read(struct vnode *vn, void *buf, size_t n, uint64_t off) {
    // Make a buffer
    struct kbuf b = {kmalloc(FILE_MAX), 0, FILE_MAX};
    if (!b.p) {
        return -ENOMEM;
    }

    // Fill it, as the file says
    int kind = vn->ino & 15;
    if (vn->ino == MOUNTS_INO) {
        vfs_report_mounts(&b);
    } else if (vn->ino == PARTS_INO) { // as Linux's: 1 KiB blocks
        kb_puts(&b, "major minor  #blocks  name\n\n");
        for (int i = 0; blk_at(i); i++) {
            struct blkdev *d = blk_at(i);
            kb_unum(&b, d->whole ? 259 : 254), kb_putc(&b, ' '), kb_unum(&b, i);
            kb_putc(&b, ' '), kb_unum(&b, d->sectors / 2), kb_putc(&b, ' ');
            kb_puts(&b, d->name), kb_putc(&b, '\n');
        }
    } else if (vn->ino == CMDLINE_INO) {
        kb_puts(&b, cmdline()), kb_putc(&b, '\n');
    } else if (vn->ino == MEMINFO_INO) { // in KiB
        kb_field(&b, "total", pmm_total_pages() * (PAGE_SIZE / 1024));
        kb_field(&b, "free", pmm_free_pages() * (PAGE_SIZE / 1024));
        kb_field(&b, "cache", blk_cache_bytes() / 1024);
    } else if (vn->ino >= NETDEV_INO && vn->ino <= NETARP_INO) {
    } else if (vn->ino >= SHM_INO && vn->ino <= MSG_INO) {
    } else {
        uint64_t fl = spin_lock_irqsave(&sched_lock);
        struct proc *p = proc_find_locked(vn->ino >> 4);
        if (p && kind == P_STATUS) {
            report_status(&b, p);
        } else if (p && kind == P_FDS) {
            report_fds(&b, p);
        } else if (p && kind == P_CMDLINE) {
            for (size_t i = 0; i < p->cmdline_len; i++) {
                kb_putc(&b, p->cmdline[i]);
            }
        }
        spin_unlock_irqrestore(&sched_lock, fl);
    }

    // Copy out the part asked for
    size_t have = b.n < b.cap ? b.n : b.cap;
    long r = 0;
    if (off < have) {
        r = have - off < n ? have - off : n;
        memcpy(buf, b.p + off, r);
    }
    kfree(b.p);
    return r;
}

static long procfs_readlink(struct vnode *vn, char *buf, size_t n) {
    (void)vn;
    char num[16], *s = num + sizeof num;
    pid_t v = curproc()->pid;
    do {
        *--s = '0' + v % 10, v /= 10;
    } while (v);
    size_t len = num + sizeof num - s;
    len = len < n ? len : n;
    memcpy(buf, s, len);
    return len;
}

static int procfs_vget(struct fs *fs, uint64_t ino, struct vnode *vn) {
    (void)fs;

    // Set the times
    vn->atime = vn->mtime = vn->ctime = time_real() / NSEC;
    vn->nlink = 1;

    // The fixed ones
    if (ino == ROOT_INO || ino == SYSVIPC_INO || ino == NET_INO) {
        vn->mode = S_IFDIR | 0555, vn->nlink = 2;
        return 0;
    }
    if (ino == SELF_INO) {
        vn->mode = S_IFLNK | 0777;
        return 0;
    }
    if (ino == SYSRQ_INO) {
        vn->mode = S_IFCHR | 0200;
        return 0;
    }
    if (ino < 16) {
        vn->mode = S_IFREG | 0444;
        return 0;
    }

    // A process's: set its owner, if it is there
    uint64_t fl = spin_lock_irqsave(&sched_lock);
    struct proc *p = proc_find_locked(ino >> 4);
    if (p) {
        vn->uid = p->cred.euid, vn->gid = p->cred.egid;
        vn->mtime = vn->ctime = p->start_time;
    }
    spin_unlock_irqrestore(&sched_lock, fl);
    if (!p || (ino & 15) > P_FDS) {
        return -ENOENT;
    }
    if ((ino & 15) == P_DIR) {
        vn->mode = S_IFDIR | 0555, vn->nlink = 2;
    } else {
        vn->mode = S_IFREG | 0444;
    }
    return 0;
}

static long sysrq_write(struct file *f, const void *buf, size_t n) {
    (void)f;
    char c;
    if (n && copy_from_user(&c, buf, 1) == 0 && c == 'c') {
        panic("sysrq: crash asked for");
    }
    return n;
}

static long sysrq_read(struct file *f, void *buf, size_t n) {
    (void)f, (void)buf, (void)n;
    return -EIO;
}

static const struct file_ops sysrq_ops = {.read = sysrq_read,
                                          .write = sysrq_write};

static int procfs_open(struct vnode *vn, int flags, struct file **out) {
    if (vn->ino != SYSRQ_INO) {
        return -ENXIO;
    }
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }
    return (*out = file_new(&sysrq_ops, flags, nullptr)) ? 0 : -ENOMEM;
}

static const struct vnode_ops procfs_vops = {
    .lookup = procfs_lookup,
    .readdir = procfs_readdir,
    .read = procfs_read,
    .readlink = procfs_readlink,
};

static void procfs_usage(struct fs *fs, struct fs_usage *u) {
    (void)fs;
    *u = (struct fs_usage){.magic = 0x9fa0, .bsize = 4096}; // Linux's procfs
}

static const struct fs_ops procfs_ops = {
    .vget = procfs_vget, .usage = procfs_usage, .open = procfs_open};

struct fs *procfs_create(void) {
    struct fs *fs = kmalloc(sizeof(*fs));
    if (fs) {
        *fs = (struct fs){.ops = &procfs_ops,
                          .vops = &procfs_vops,
                          .name = "procfs",
                          .root_ino = ROOT_INO};
    }
    return fs;
}
