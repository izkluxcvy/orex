#include <stddef.h>
#include <stdint.h>

#include <blk.h>
#include <cred.h>
#include <errno.h>
#include <exec.h>
#include <fd.h>
#include <futex.h>
#include <ipc.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memcpy.h>
#include <memset.h>
#include <printf.h>
#include <proc.h>
#include <random.h>
#include <reboot.h>
#include <resource.h>
#include <signal.h>
#include <syscall.h>
#include <thread.h>
#include <uaccess.h>
#include <vfs.h>
#include <vm.h>

#include <cpufunc.h>
#include <user.h>

#define AT_SYMLINK_FOLLOW 0x400

struct upath {
    char *path;
    struct vnode *base;
};

static long get_path(long dirfd, const char *upath, struct upath *u) {
    u->base = nullptr;
    if (!(u->path = kmalloc(PATH_MAX))) {
        return -ENOMEM;
    }
    long len = copy_string_from_user(u->path, upath, PATH_MAX);
    if (len < 0) {
        kfree(u->path);
        return len;
    }
    if (u->path[0] != '/' && dirfd != AT_FDCWD) {
        struct file *f = fd_get(dirfd);
        long err = !f                                      ? -EBADF
                   : !f->vnode || !S_ISDIR(f->vnode->mode) ? -ENOTDIR
                                                           : 0;
        if (err) {
            kfree(u->path);
            return err;
        }
        u->base = f->vnode;
    }
    return 0;
}

static void put_path(struct upath *u) { kfree(u->path); }

static int empty_path(const char *upath, long flags) {
    char c;
    return (flags & AT_EMPTY_PATH) && copy_from_user(&c, upath, 1) == 0 &&
           c == '\0';
}

static long at_vnode(long dirfd, const char *upath, long flags,
                     struct vnode **out) {
    if (!upath || empty_path(upath, flags)) {
        struct file *f = fd_get(dirfd);
        if (dirfd == AT_FDCWD) {
            return vfs_lookup(nullptr, ".", 0, out);
        }
        if (!f || !f->vnode) {
            return f ? -EINVAL : -EBADF;
        }
        *out = vnode_ref(f->vnode);
        return 0;
    }

    struct upath u;
    long err = get_path(dirfd, upath, &u);
    if (err) {
        return err;
    }
    err = vfs_lookup(u.base, u.path,
                     (flags & AT_SYMLINK_NOFOLLOW) ? 0 : VFS_FOLLOW, out);
    put_path(&u);
    return err;
}

static long sys_openat(long dirfd, const char *upath, long flags, long mode) {
    struct upath u;
    long err = get_path(dirfd, upath, &u);
    if (err) {
        return err;
    }
    struct file *f;
    err = vfs_open(u.base, u.path, (int)flags, (uint32_t)mode, &f);
    put_path(&u);
    if (err) {
        return err;
    }
    f->flags &= O_STATUS;
    int fd = fd_install(f, 0, open_to_fd_flags(flags));
    if (fd < 0) {
        file_unref(f);
    }
    return fd;
}

static void fill_file_stat(struct file *file, struct stat *stat) {
    if (file->vnode) {
        vfs_stat(file->vnode, stat);
    } else {
        memset(stat, 0, sizeof(*stat));
        stat->st_mode = file->ops->ioctl ? S_IFCHR | 0620 : S_IFIFO | 0600;
    }
}

static long sys_fstat(long fd, struct stat *ust) {
    struct file *f = fd_get(fd);
    if (!f) {
        return -EBADF;
    }
    struct stat st;
    fill_file_stat(f, &st);
    return copy_to_user(ust, &st, sizeof(st));
}

static long sys_fstatat(long dirfd, const char *upath, struct stat *ust,
                        long flags) {
    if (flags & ~(long)(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) {
        return -EINVAL;
    }
    if (empty_path(upath, flags) && dirfd != AT_FDCWD) {
        return sys_fstat(dirfd, ust);
    }
    struct vnode *vn;
    long err = at_vnode(dirfd, upath, flags, &vn);
    if (err) {
        return err;
    }
    struct stat st;
    vfs_stat(vn, &st);
    vnode_put(vn);
    return copy_to_user(ust, &st, sizeof(st));
}

struct dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[];
} __attribute__((packed));

#define DENTS_MAX 65536

static long sys_getdents64(long fd, void *ubuf, long count) {
    struct file *f = fd_get_io(fd);
    if (!f) {
        return -EBADF;
    }
    if (!f->vnode || !S_ISDIR(f->vnode->mode)) {
        return -ENOTDIR;
    }
    if (count < 0 || uaccess_prepare(ubuf, (size_t)count, 1) != 0) {
        return -EFAULT;
    }
    if (count > DENTS_MAX) {
        count = DENTS_MAX;
    }

    struct vfs_dirent *de = kmalloc(sizeof(*de));
    uint8_t *out = kmalloc(count ? (size_t)count : 1);
    if (!de || !out) {
        kfree(de);
        kfree(out);
        return -ENOMEM;
    }
    long used = 0;

    while (1) {
        uint64_t pos = (uint64_t)f->offset;
        int got = f->vnode->fs->vops->readdir(f->vnode, &pos, de);
        if (got <= 0) {
            if (got < 0 && used == 0) {
                used = got;
            }
            break;
        }

        size_t namelen = 0;
        while (de->name[namelen]) {
            namelen++;
        }
        size_t reclen =
            (sizeof(struct dirent64) + namelen + 1 + 7) & ~(size_t)7;
        if ((size_t)(count - used) < reclen) {
            if (used == 0) {
                used = -EINVAL;
            }
            break;
        }

        struct dirent64 *d = (struct dirent64 *)(out + used);
        d->d_ino = de->ino;
        d->d_off = (int64_t)pos;
        d->d_reclen = (uint16_t)reclen;
        d->d_type = de->type;
        memcpy(d->d_name, de->name, namelen + 1);
        used += (long)reclen;
        f->offset = (long)pos;
    }

    kfree(de);
    if (used > 0 && copy_to_user(ubuf, out, (size_t)used) != 0) {
        used = -EFAULT;
    }
    kfree(out);
    if (used > 0) {
        vfs_accessed(f->vnode);
    }
    return used;
}

static long sys_mkdirat(long dirfd, const char *upath, long mode) {
    struct upath u;
    long err = get_path(dirfd, upath, &u);
    if (err) {
        return err;
    }
    err = vfs_mkdir(u.base, u.path, (uint32_t)mode);
    put_path(&u);
    return err;
}

static uint64_t dev_decode(uint64_t dev) {
    uint64_t major = ((dev >> 8) & 0xfff) | ((dev >> 32) & ~0xfffULL);
    uint64_t minor = (dev & 0xff) | ((dev >> 12) & ~0xffULL);
    return (major << 8) | minor;
}

static long sys_mknodat(long dirfd, const char *upath, long mode, long dev) {
    struct upath u;
    long err = get_path(dirfd, upath, &u);
    if (err) {
        return err;
    }
    err = vfs_mknod(u.base, u.path, (uint32_t)mode, dev_decode((uint64_t)dev));
    put_path(&u);
    return err;
}

static long sys_unlinkat(long dirfd, const char *upath, long flags) {
    if (flags & ~(long)AT_REMOVEDIR) {
        return -EINVAL;
    }
    struct upath u;
    long err = get_path(dirfd, upath, &u);
    if (err) {
        return err;
    }
    err = (flags & AT_REMOVEDIR) ? vfs_rmdir(u.base, u.path)
                                 : vfs_unlink(u.base, u.path);
    put_path(&u);
    return err;
}

static long sys_symlinkat(const char *utarget, long dirfd, const char *upath) {
    struct upath t, u;
    long err = get_path(AT_FDCWD, utarget, &t);
    if (err) {
        return err;
    }
    if ((err = get_path(dirfd, upath, &u)) == 0) {
        err = vfs_symlink(t.path, u.base, u.path);
        put_path(&u);
    }
    put_path(&t);
    return err;
}

static long sys_readlinkat(long dirfd, const char *upath, char *ubuf,
                           long size) {
    if (size <= 0) {
        return -EINVAL;
    }
    struct upath u;
    long err = get_path(dirfd, upath, &u);
    if (err) {
        return err;
    }
    char *buf = kmalloc(PATH_MAX);
    err = buf ? vfs_readlink(u.base, u.path, buf, PATH_MAX) : -ENOMEM;
    put_path(&u);
    if (err > size) {
        err = size;
    }
    if (err > 0 && copy_to_user(ubuf, buf, (size_t)err) != 0) {
        err = -EFAULT;
    }
    kfree(buf);
    return err;
}

static long sys_linkat(long odirfd, const char *uold, long ndirfd,
                       const char *unew, long flags) {
    if (flags & ~(long)AT_SYMLINK_NOFOLLOW) {
        return -EINVAL;
    }
    struct upath o, n;
    long err = get_path(odirfd, uold, &o);
    if (err) {
        return err;
    }
    if ((err = get_path(ndirfd, unew, &n)) == 0) {
        err = vfs_link(o.base, o.path, n.base, n.path,
                       (flags & AT_SYMLINK_NOFOLLOW) ? VFS_FOLLOW : 0);
        put_path(&n);
    }
    put_path(&o);
    return err;
}

static long sys_renameat2(long odirfd, const char *uold, long ndirfd,
                          const char *unew, long flags) {
    struct upath o, n;
    long err = get_path(odirfd, uold, &o);
    if (err) {
        return err;
    }
    if ((err = get_path(ndirfd, unew, &n)) == 0) {
        err = vfs_rename(o.base, o.path, n.base, n.path, (int)flags);
        put_path(&n);
    }
    put_path(&o);
    return err;
}

static long sys_truncate(const char *upath, long size) {
    struct vnode *vn;
    long err = at_vnode(AT_FDCWD, upath, 0, &vn);
    if (err) {
        return err;
    }
    if (S_ISDIR(vn->mode)) {
        err = -EISDIR;
    } else if ((err = vfs_check_permission(vn, W_OK, 0)) == 0) {
        err = vfs_truncate(vn, size);
    }
    vnode_put(vn);
    return err;
}

static long sys_ftruncate(long fd, long size) {
    struct file *f = fd_get_io(fd);
    if (!f) {
        return -EBADF;
    }
    if (!f->vnode || !S_ISREG(f->vnode->mode) ||
        (f->flags & O_ACCMODE) == O_RDONLY) {
        return (f->flags & O_ACCMODE) == O_RDONLY ? -EBADF : -EINVAL;
    }
    return vfs_truncate(f->vnode, size);
}

static long sys_faccessat(long dirfd, const char *upath, long mode,
                          long flags) {
    if ((mode & ~(long)(R_OK | W_OK | X_OK)) ||
        (flags & ~(long)(AT_EACCESS | AT_SYMLINK_NOFOLLOW))) {
        return -EINVAL;
    }
    struct upath u;
    long err = get_path(dirfd, upath, &u);
    if (err) {
        return err;
    }
    int vflags = ((flags & AT_SYMLINK_NOFOLLOW) ? 0 : VFS_FOLLOW) |
                 ((flags & AT_EACCESS) ? 0 : VFS_REAL);
    err = vfs_access(u.base, u.path, (int)mode, vflags);
    put_path(&u);
    return err;
}

static long attr_at(long dirfd, const char *upath, long flags, int chmod,
                    long a, long b) {
    if (flags & ~(long)(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) {
        return -EINVAL;
    }
    struct vnode *vn;
    long err;
    if (!upath) {
        struct file *f = fd_get_io(dirfd);
        if (!f) {
            return -EBADF;
        }
        if (!f->vnode) {
            return -EINVAL;
        }
        vn = vnode_ref(f->vnode);
    } else if ((err = at_vnode(dirfd, upath, flags, &vn)) != 0) {
        return err;
    }
    if (chmod && S_ISLNK(vn->mode)) {
        err = -EOPNOTSUPP;
    } else {
        err = chmod ? vfs_chmod(vn, (uint32_t)a)
                    : vfs_chown(vn, (uint32_t)a, (uint32_t)b);
    }
    vnode_put(vn);
    return err;
}

static long sys_utimensat(long dirfd, const char *upath,
                          const struct k_timespec *utimes, long flags) {
    struct k_timespec ts[2];
    if (flags & ~(long)AT_SYMLINK_NOFOLLOW) {
        return -EINVAL;
    }
    if (utimes && copy_from_user(ts, utimes, sizeof(ts)) != 0) {
        return -EFAULT;
    }
    struct vnode *vn;
    long err;
    if (!upath) {
        struct file *f = fd_get_io(dirfd);
        if (!f || !f->vnode) {
            return -EBADF;
        }
        vn = vnode_ref(f->vnode);
    } else if ((err = at_vnode(dirfd, upath, flags, &vn)) != 0) {
        return err;
    }
    err = vfs_utimes(vn, utimes ? ts : nullptr);
    vnode_put(vn);
    return err;
}

static long sys_umask(long mask) {
    struct proc *p = curproc();
    long old = p->umask;
    p->umask = (uint32_t)mask & 0777;
    return old;
}

static long sys_chdir(const char *upath) {
    struct vnode *vn;
    long err = at_vnode(AT_FDCWD, upath, 0, &vn);
    if (err) {
        return err;
    }
    err = vfs_chdir(vn);
    vnode_put(vn);
    return err;
}

static long sys_fchdir(long fd) {
    struct file *f = fd_get(fd);
    if (!f) {
        return -EBADF;
    }
    return f->vnode ? vfs_chdir(f->vnode) : -ENOTDIR;
}

static long sys_getcwd(char *ubuf, long size) {
    if (size <= 0) {
        return size ? -EINVAL : -ERANGE;
    }
    char *buf = kmalloc(PATH_MAX);
    if (!buf) {
        return -ENOMEM;
    }
    long len = vfs_getcwd(buf, (size_t)size);
    if (len > 0 && copy_to_user(ubuf, buf, (size_t)len) != 0) {
        len = -EFAULT;
    }
    kfree(buf);
    return len;
}

/*
 * uname and statfs
 */

#define UTS_LEN 65

struct utsname {
    char sysname[UTS_LEN], nodename[UTS_LEN], release[UTS_LEN];
    char version[UTS_LEN], machine[UTS_LEN], domainname[UTS_LEN];
};

static char hostname[UTS_LEN] = "orex";

static void copy_name(char *dst, const char *src) {
    size_t i = 0;
    for (; src[i] && i < UTS_LEN - 1; i++) {
        dst[i] = src[i];
    }
    dst[i] = '\0';
}

static long sys_uname(struct utsname *u) {
    struct utsname n = {0};
    copy_name(n.sysname, "orex");
    copy_name(n.nodename, hostname);
    copy_name(n.release, "0.1");
    copy_name(n.version, "#1 " __DATE__);
    copy_name(n.machine, MACHINE_NAME);
    copy_name(n.domainname, "(none)");
    return copy_to_user(u, &n, sizeof(n));
}

static long sys_sethostname(const char *uname, long len) {
    char name[UTS_LEN];
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }
    if (len < 0 || len >= UTS_LEN) {
        return -EINVAL;
    }
    if (copy_from_user(name, uname, (size_t)len) != 0) {
        return -EFAULT;
    }
    name[len] = '\0';
    copy_name(hostname, name);
    return 0;
}

struct k_statfs {
    int64_t type, bsize, blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    int64_t namelen, frsize, flags, spare[4];
};

#define ST_RDONLY 1

static long statfs_of(struct vnode *vn, struct k_statfs *ust) {
    struct fs_usage u = {.bsize = 4096};
    if (vn->fs->ops->usage) {
        vn->fs->ops->usage(vn->fs, &u);
    }
    struct k_statfs st = {.type = (int64_t)u.magic,
                          .bsize = (int64_t)u.bsize,
                          .blocks = (int64_t)u.blocks,
                          .bfree = (int64_t)u.bfree,
                          .bavail = (int64_t)u.bavail,
                          .files = (int64_t)u.files,
                          .ffree = (int64_t)u.ffree,
                          .fsid = {(int32_t)vn->fs->dev, 0},
                          .namelen = NAME_MAX,
                          .frsize = (int64_t)u.bsize,
                          .flags = vn->fs->vops->write ? 0 : ST_RDONLY};
    return copy_to_user(ust, &st, sizeof(st));
}

static long sys_statfs(const char *upath, struct k_statfs *ust) {
    struct vnode *vn;
    long err = at_vnode(AT_FDCWD, upath, 0, &vn);
    if (err) {
        return err;
    }
    err = statfs_of(vn, ust);
    vnode_put(vn);
    return err;
}

static long sys_fstatfs(long fd, struct k_statfs *ust) {
    struct file *f = fd_get(fd);
    if (!f) {
        return -EBADF;
    }
    if (!f->vnode) {
        return -ENOSYS;
    }
    return statfs_of(f->vnode, ust);
}

static long sys_getrlimit(long which, struct rlimit64 *uold) {
    return sys_prlimit64(0, which, nullptr, uold);
}

static long sys_setrlimit(long which, const struct rlimit64 *unew) {
    return sys_prlimit64(0, which, unew, nullptr);
}

static long sys_get_robust_list(long tid, uintptr_t *uhead, size_t *ulen) {
    uint64_t lf = spin_lock_irqsave(&sched_lock);
    struct thread *t = tid ? proc_find_thread_locked((pid_t)tid) : curthread;
    uintptr_t head = t ? t->robust_list : 0;
    int ours = t && t->proc == curproc();
    spin_unlock_irqrestore(&sched_lock, lf);
    if (!t) {
        return -ESRCH;
    }
    if (!ours) {
        return -EPERM;
    }
    size_t len = 24;
    if (copy_to_user(uhead, &head, sizeof(head)) != 0 ||
        copy_to_user(ulen, &len, sizeof(len)) != 0) {
        return -EFAULT;
    }
    return 0;
}

#define THREAD_FLAGS                                                           \
    (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD)
#define THREAD_EXTRA                                                           \
    (CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID |                      \
     CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID | CLONE_DETACHED)
#define FORK_EXTRA                                                             \
    (CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID)

static long sys_clone(unsigned long flags, uintptr_t sp, int *uptid, int *uctid,
                      uintptr_t tls) {
    if (flags & CLONE_THREAD) {
        if ((flags & THREAD_FLAGS) != THREAD_FLAGS ||
            (flags & ~(unsigned long)(THREAD_FLAGS | THREAD_EXTRA | 0xff))) {
            return -EINVAL;
        }
        return proc_clone_thread(flags, sp, uptid, uctid, tls);
    }
    unsigned long rest = flags & ~(unsigned long)0xff;
    if (rest == (CLONE_VM | CLONE_VFORK)) {
        rest = 0;
    }
    if ((rest & ~(unsigned long)FORK_EXTRA) || ((flags & 0xff) != SIGCHLD)) {
        return -EINVAL;
    }
    if (sp) {
        return -EINVAL;
    }
    pid_t pid = proc_fork();
    if (pid > 0 && (flags & CLONE_PARENT_SETTID) &&
        copy_to_user(uptid, &pid, sizeof(pid)) != 0) {
        return -EFAULT;
    }
    return pid;
}

static long do_execve(long dirfd, const char *upath, const char *const *uargv,
                      const char *const *uenvp, long flags) {
    if (flags & ~(long)(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) {
        return -EINVAL;
    }
    char *path = kmalloc(PATH_MAX);
    if (!path) {
        return -ENOMEM;
    }
    long err = copy_string_from_user(path, upath, PATH_MAX);
    struct vnode *given = nullptr;
    if (err >= 0 && (dirfd != AT_FDCWD || flags)) {
        err = at_vnode(dirfd, upath, flags, &given);
    }
    struct exec_args a;
    if (err >= 0) {
        err = exec_args_from_user(&a, uargv, uenvp);
    }
    if (err >= 0) {
        err = proc_exec(path[0] ? path : "fexecve", given, &a);
        exec_args_free(&a);
    }
    if (given) {
        vnode_put(given);
    }
    kfree(path);
    return err < 0 ? err : 0;
}

static long sys_execve(const char *upath, const char *const *uargv,
                       const char *const *uenvp) {
    return do_execve(AT_FDCWD, upath, uargv, uenvp, 0);
}

/*
 * scheduling
 */

struct k_sched_param {
    int32_t priority;
};

static long sched_target_locked(long tid, struct thread **out, int change) {
    struct thread *t = tid ? proc_find_thread_locked((pid_t)tid) : curthread;
    *out = t;
    if (!t) {
        return -ESRCH;
    }
    struct cred *c = &curproc()->cred;
    struct cred *o = &t->proc->cred;
    if (change && c->euid != 0 && c->euid != o->ruid && c->euid != o->euid) {
        return -EPERM;
    }
    return 0;
}

static long sched_target(long tid, int change) {
    struct thread *t;
    uint64_t f = spin_lock_irqsave(&sched_lock);
    long err = sched_target_locked(tid, &t, change);
    spin_unlock_irqrestore(&sched_lock, f);
    return err;
}

static long sys_sched_setscheduler(long tid, long policy,
                                   const struct k_sched_param *up, int keep) {
    struct k_sched_param p;
    struct thread *t;
    if (tid < 0 || !up) {
        return -EINVAL;
    }
    if (copy_from_user(&p, up, sizeof(p)) != 0) {
        return -EFAULT;
    }
    uint64_t f = spin_lock_irqsave(&sched_lock);
    long err = sched_target_locked(tid, &t, 1);
    if (!err && keep) {
        policy = t->policy;
    }
    if (err) {
    } else if (policy != SCHED_OTHER && policy != SCHED_FIFO &&
               policy != SCHED_RR) {
        err = -EINVAL;
    } else if (p.priority < sched_get_priority_min((int)policy) ||
               p.priority > sched_get_priority_max((int)policy)) {
        err = -EINVAL;
    } else if (policy != SCHED_OTHER && curproc()->cred.euid != 0) {
        err = -EPERM;
    } else if (sched_setscheduler_locked(t, (int)policy, p.priority)) {
        err = -EINVAL;
    }
    spin_unlock_irqrestore(&sched_lock, f);
    if (!err) {
        sched_preempt();
    }
    return err;
}

static long sys_sched_get(long tid, struct k_sched_param *up, int which) {
    struct thread *t;
    if (tid < 0) {
        return -EINVAL;
    }
    uint64_t f = spin_lock_irqsave(&sched_lock);
    long err = sched_target_locked(tid, &t, 0);
    int policy = err ? 0 : t->policy;
    int prio = err ? 0 : t->base_priority;
    spin_unlock_irqrestore(&sched_lock, f);
    if (err) {
        return err;
    }
    if (which == 0) {
        return policy;
    }
    struct k_sched_param p = {.priority = prio};
    return copy_to_user(up, &p, sizeof(p));
}

static long sys_sched_affinity(long tid, unsigned long len, uint64_t *umask,
                               int set) {
    long err = tid < 0 ? -ESRCH : sched_target(tid, set);
    if (err) {
        return err;
    }
    uint64_t online = ncpu == 64 ? ~0ULL : (1ULL << ncpu) - 1;
    if (set) {
        uint64_t m = 0;
        if (copy_from_user(&m, umask, len < 8 ? len : 8) != 0) {
            return -EFAULT;
        }
        return m & online ? 0 : -EINVAL;
    }
    if (len < 8 || len % 8) {
        return -EINVAL;
    }
    err = copy_to_user(umask, &online, 8);
    return err ? err : 8;
}

static long sys_sched_rr_get_interval(long tid, struct k_timespec *uts) {
    long err = sched_target(tid, 0);
    if (err) {
        return err;
    }
    struct k_timespec ts = {0, (int64_t)SCHED_QUANTUM * TICK_NS};
    return copy_to_user(uts, &ts, sizeof(ts));
}

#define PRIO_PROCESS 0
#define PRIO_PGRP    1
#define PRIO_USER    2

static long sys_priority(long which, long who, long nice, int set) {
    struct proc *self = curproc();
    long found = 0, best = -100, err = 0;
    uint64_t f = spin_lock_irqsave(&sched_lock);
    for (struct proc *p = proc_list; p; p = p->all_next) {
        int match = which == PRIO_PROCESS ? p->pid == (who ? who : self->pid)
                    : which == PRIO_PGRP  ? p->pgid == (who ? who : self->pgid)
                    : which == PRIO_USER
                        ? p->cred.ruid == (uid_t)(who ? who : self->cred.ruid)
                        : -1;
        if (match < 0) {
            err = -EINVAL;
            break;
        }
        if (!match || p->state != PROC_ALIVE) {
            continue;
        }
        found = 1;
        if (!set) {
            best = 20 - p->nice > best ? 20 - p->nice : best;
            continue;
        }
        if (self->cred.euid != 0 && self->cred.euid != p->cred.ruid &&
            self->cred.euid != p->cred.euid) {
            err = -EPERM;
            continue;
        }
        int v = nice < -20 ? -20 : nice > 19 ? 19 : (int)nice;
        if (v < p->nice && self->cred.euid != 0) {
            err = -EACCES;
            continue;
        }
        p->nice = v;
    }
    spin_unlock_irqrestore(&sched_lock, f);
    if (err) {
        return err;
    }
    return !found ? -ESRCH : set ? 0 : best;
}

long sys_mount(const char *src, const char *target, const char *type,
               unsigned long flags, const void *data);
long sys_umount2(const char *target, int flags);

#define REBOOT_MAGIC1   0xfee1deadUL
#define REBOOT_RESTART  0x01234567UL
#define REBOOT_HALT     0xcdef0123UL
#define REBOOT_POWEROFF 0x4321fedcUL
#define REBOOT_CAD_ON   0x89abcdefUL
#define REBOOT_CAD_OFF  0UL

long sys_reboot(unsigned long magic, unsigned long magic2, unsigned long cmd) {
    // Check root and magic
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }
    if (magic != REBOOT_MAGIC1 ||
        (magic2 != 672274793 && magic2 != 85072278 && magic2 != 369367448 &&
         magic2 != 537993216)) {
        return -EINVAL;
    }

    // Handle command
    switch (cmd) {
    case REBOOT_CAD_ON:
    case REBOOT_CAD_OFF:
        return 0;
    case REBOOT_RESTART:
    case REBOOT_HALT:
    case REBOOT_POWEROFF:
        break;
    default:
        return -EINVAL;
    }

    // Sync, then restart, poweroff or halt
    printf("\nreboot: syncing filesystems\n");
    vfs_shutdown();
    if (cmd == REBOOT_RESTART) {
        printf("reboot: restarting\n");
        machdep_reset();
    }
    if (cmd == REBOOT_POWEROFF) {
        printf("reboot: powering off\n");
        machdep_poweroff();
    }
    machdep_halt();
}

#define RUSAGE_SIZE 144

static long sys_wait4(long pid, int *ustatus, long options, void *urusage) {
    if (options & ~(long)(WNOHANG | WUNTRACED | WCONTINUED) ||
        pid == INT32_MIN) {
        return -EINVAL;
    }
    if (ustatus && uaccess_prepare(ustatus, sizeof(int), 1) != 0) {
        return -EFAULT;
    }
    int status = 0;
    char ru[RUSAGE_SIZE] = {0};
    pid_t ret =
        proc_wait((pid_t)pid, &status, (int)options | WEXITED, nullptr, ru);
    if (ret > 0 && ustatus) {
        copy_to_user(ustatus, &status, sizeof(status));
    }
    if (ret >= 0 && urusage && copy_to_user(urusage, ru, sizeof(ru)) != 0) {
        return -EFAULT;
    }
    return ret;
}

#define P_ALL  0
#define P_PID  1
#define P_PGID 2

static long sys_waitid(long idtype, long id, struct siginfo *uinfo,
                       long options, void *urusage) {
    long allowed = WNOHANG | WUNTRACED | WEXITED | WCONTINUED | WNOWAIT;
    if ((options & ~allowed) ||
        ~(options & (WEXITED | WUNTRACED | WCONTINUED))) {
        return -EINVAL;
    }
    pid_t pid;
    switch (idtype) {
    case P_ALL:
        pid = -1;
        break;
    case P_PID:
        if (id <= 0) {
            return -EINVAL;
        }
        pid = (pid_t)id;
        break;
    case P_PGID:
        if (id < 0) {
            return -EINVAL;
        }
        pid = id ? (pid_t)-id : 0;
        break;
    default:
        return -EINVAL;
    }
    struct siginfo info = {0};
    char ru[RUSAGE_SIZE] = {0};
    pid_t ret = proc_wait(pid, nullptr, (int)options, &info, ru);
    if (ret < 0) {
        return ret;
    }
    if (uinfo && copy_to_user(uinfo, &info, sizeof(info)) != 0) {
        return -EFAULT;
    }
    if (urusage && copy_to_user(urusage, ru, sizeof(ru)) != 0) {
        return -EFAULT;
    }
    return 0;
}

long syscall_dispatch(long nr, long a0, long a1, long a2, long a3, long a4,
                      long a5) {
    switch (nr) {
    case SYS_mmap:
        return sys_mmap((uintptr_t)a0, (size_t)a1, a2, a3, a4, a5);
    case SYS_mprotect:
        return sys_mprotect((uintptr_t)a0, (size_t)a1, a2);
    case SYS_munmap:
        return sys_munmap((uintptr_t)a0, (size_t)a1);
    case SYS_brk:
        return sys_brk((uintptr_t)a0);
    case SYS_read:
        return sys_read(a0, (void *)a1, a2);
    case SYS_write:
        return sys_write(a0, (const void *)a1, a2);
    case SYS_readv:
        return sys_readv(a0, (const void *)a1, a2);
    case SYS_writev:
        return sys_writev(a0, (const void *)a1, a2);
    case SYS_pread64:
        return sys_pread64(a0, (void *)a1, a2, a3);
    case SYS_pwrite64:
        return sys_pwrite64(a0, (const void *)a1, a2, a3);
    case SYS_open:
        return sys_openat(AT_FDCWD, (const char *)a0, a1, a2);
    case SYS_openat:
        return sys_openat(a0, (const char *)a1, a2, a3);
    case SYS_close:
        return sys_close(a0);
    case SYS_stat:
        return sys_fstatat(AT_FDCWD, (const char *)a0, (struct stat *)a1, 0);
    case SYS_lstat:
        return sys_fstatat(AT_FDCWD, (const char *)a0, (struct stat *)a1,
                           AT_SYMLINK_NOFOLLOW);
    case SYS_fstat:
        return sys_fstat(a0, (struct stat *)a1);
    case SYS_newfstatat:
        return sys_fstatat(a0, (const char *)a1, (struct stat *)a2, a3);
    case SYS_getdents64:
        return sys_getdents64(a0, (void *)a1, a2);
    case SYS_mkdir:
        return sys_mkdirat(AT_FDCWD, (const char *)a0, a1);
    case SYS_mkdirat:
        return sys_mkdirat(a0, (const char *)a1, a2);
    case SYS_rmdir:
        return sys_unlinkat(AT_FDCWD, (const char *)a0, AT_REMOVEDIR);
    case SYS_unlink:
        return sys_unlinkat(AT_FDCWD, (const char *)a0, 0);
    case SYS_unlinkat:
        return sys_unlinkat(a0, (const char *)a1, a2);
    case SYS_access:
        return sys_faccessat(AT_FDCWD, (const char *)a0, a1, 0);
    case SYS_faccessat:
        return sys_faccessat(a0, (const char *)a1, a2, 0);
    case SYS_faccessat2:
        return sys_faccessat(a0, (const char *)a1, a2, a3);
    case SYS_chmod:
        return attr_at(AT_FDCWD, (const char *)a0, 0, 1, a1, 0);
    case SYS_fchmod:
        return attr_at(a0, nullptr, 0, 1, a1, 0);
    case SYS_fchmodat:
        return attr_at(a0, (const char *)a1, 0, 1, a2, 0);
    case SYS_mknod:
        return sys_mknodat(AT_FDCWD, (const char *)a0, a1, a2);
    case SYS_mknodat:
        return sys_mknodat(a0, (const char *)a1, a2, a3);
    case SYS_symlink:
        return sys_symlinkat((const char *)a0, AT_FDCWD, (const char *)a1);
    case SYS_symlinkat:
        return sys_symlinkat((const char *)a0, a1, (const char *)a2);
    case SYS_readlink:
        return sys_readlinkat(AT_FDCWD, (const char *)a0, (char *)a1, a2);
    case SYS_readlinkat:
        return sys_readlinkat(a0, (const char *)a1, (char *)a2, a3);
    case SYS_link:
        return sys_linkat(AT_FDCWD, (const char *)a0, AT_FDCWD,
                          (const char *)a1, 0);
    case SYS_linkat:
        return sys_linkat(a0, (const char *)a1, a2, (const char *)a3, a4);
    case SYS_rename:
        return sys_renameat2(AT_FDCWD, (const char *)a0, AT_FDCWD,
                             (const char *)a1, 0);
    case SYS_renameat:
        return sys_renameat2(a0, (const char *)a1, a2, (const char *)a3, 0);
    case SYS_renameat2:
        return sys_renameat2(a0, (const char *)a1, a2, (const char *)a3, a4);
    case SYS_truncate:
        return sys_truncate((const char *)a0, a1);
    case SYS_ftruncate:
        return sys_ftruncate(a0, a1);
    case SYS_poll:
        return sys_poll((void *)a0, a1, a2);
    case SYS_ppoll:
        return sys_ppoll((void *)a0, a1, (const struct k_timespec *)a2,
                         (const uint64_t *)a3, a4);
    case SYS_select:
        return sys_select(a0, (void *)a1, (void *)a2, (void *)a3, (void *)a4);
    case SYS_pselect6:
        return sys_pselect6(a0, (void *)a1, (void *)a2, (void *)a3,
                            (const struct k_timespec *)a4, (const void *)a5);
    case SYS_uname:
        return sys_uname((struct utsname *)a0);
    case SYS_sethostname:
        return sys_sethostname((const char *)a0, a1);
    case SYS_statfs:
        return sys_statfs((const char *)a0, (struct k_statfs *)a1);
    case SYS_fstatfs:
        return sys_fstatfs(a0, (struct k_statfs *)a1);
    case SYS_getrlimit:
        return sys_getrlimit(a0, (struct rlimit64 *)a1);
    case SYS_setrlimit:
        return sys_setrlimit(a0, (const struct rlimit64 *)a1);
    case SYS_prlimit64:
        return sys_prlimit64(a0, a1, (const struct rlimit64 *)a2,
                             (struct rlimit64 *)a3);
    case SYS_fchmodat2:
        return attr_at(a0, (const char *)a1, a3, 1, a2, 0);
    case SYS_chown:
        return attr_at(AT_FDCWD, (const char *)a0, 0, 0, a1, a2);
    case SYS_lchown:
        return attr_at(AT_FDCWD, (const char *)a0, AT_SYMLINK_NOFOLLOW, 0, a1,
                       a2);
    case SYS_fchown:
        return attr_at(a0, nullptr, 0, 0, a1, a2);
    case SYS_fchownat:
        return attr_at(a0, (const char *)a1, a4, 0, a2, a3);
    case SYS_utimensat:
        return sys_utimensat(a0, (const char *)a1,
                             (const struct k_timespec *)a2, a3);
    case SYS_fcntl:
        return sys_fcntl(a0, a1, a2);
    case SYS_flock:
        return sys_flock(a0, a1);
    case SYS_fsync:
    case SYS_fdatasync:
        return sys_fsync(a0);
    case SYS_mount:
        return sys_mount((const char *)a0, (const char *)a1, (const char *)a2,
                         (unsigned long)a3, (const void *)a4);
    case SYS_umount2:
        return sys_umount2((const char *)a0, (int)a1);
    case SYS_reboot:
        return sys_reboot((unsigned long)a0, (unsigned long)a1,
                          (unsigned long)a2);
    case SYS_sync:
        return blk_sync(), 0;
    case SYS_umask:
        return sys_umask(a0);
    case SYS_getuid:
        return sys_getuid();
    case SYS_geteuid:
        return sys_geteuid();
    case SYS_getgid:
        return sys_getgid();
    case SYS_getegid:
        return sys_getegid();
    case SYS_setuid:
        return sys_setuid(a0);
    case SYS_setgid:
        return sys_setgid(a0);
    case SYS_setreuid:
        return sys_setreuid(a0, a1);
    case SYS_setregid:
        return sys_setregid(a0, a1);
    case SYS_setresuid:
        return sys_setresuid(a0, a1, a2);
    case SYS_setresgid:
        return sys_setresgid(a0, a1, a2);
    case SYS_getresuid:
        return sys_getresuid((uid_t *)a0, (uid_t *)a1, (uid_t *)a2);
    case SYS_getresgid:
        return sys_getresgid((gid_t *)a0, (gid_t *)a1, (gid_t *)a2);
    case SYS_getgroups:
        return sys_getgroups(a0, (gid_t *)a1);
    case SYS_setgroups:
        return sys_setgroups(a0, (const gid_t *)a1);
    case SYS_chdir:
        return sys_chdir((const char *)a0);
    case SYS_fchdir:
        return sys_fchdir(a0);
    case SYS_getcwd:
        return sys_getcwd((char *)a0, a1);
    case SYS_lseek:
        return sys_lseek(a0, a1, a2);
    case SYS_msync:
        return sys_msync((uintptr_t)a0, (size_t)a1, a2);
    case SYS_set_robust_list:
        if (a1 != 24) {
            return -EINVAL;
        }
        curthread->robust_list = (uintptr_t)a0;
        return 0;
    case SYS_get_robust_list:
        return sys_get_robust_list(a0, (uintptr_t *)a1, (size_t *)a2);
    case SYS_ioctl:
        return sys_ioctl(a0, a1, (void *)a2);
    case SYS_rt_sigaction:
        return sys_rt_sigaction(a0, (const struct k_sigaction *)a1,
                                (struct k_sigaction *)a2, a3);
    case SYS_rt_sigprocmask:
        return sys_rt_sigprocmask(a0, (const uint64_t *)a1, (uint64_t *)a2, a3);
    case SYS_rt_sigreturn:
        return sys_rt_sigreturn();
    case SYS_rt_sigpending:
        return sys_rt_sigpending((uint64_t *)a0, a1);
    case SYS_rt_sigsuspend:
        return sys_rt_sigsuspend((const uint64_t *)a0, a1);
    case SYS_rt_sigtimedwait:
        return sys_rt_sigtimedwait((const uint64_t *)a0, (struct siginfo *)a1,
                                   (const void *)a2, a3);
    case SYS_rt_sigqueueinfo:
        return sys_rt_sigqueueinfo(a0, a1, (const struct siginfo *)a2);
    case SYS_sigaltstack:
        return sys_sigaltstack((const struct k_stack *)a0,
                               (struct k_stack *)a1);
    case SYS_pause:
        return sys_pause();
    case SYS_tkill:
        return sys_tgkill(-1, a1, a2);
    case SYS_tgkill:
        return sys_tgkill(a0, a1, a2);
    case SYS_clock_gettime:
        return sys_clock_gettime(a0, (struct k_timespec *)a1);
    case SYS_clock_settime:
        return sys_clock_settime(a0, (const struct k_timespec *)a1);
    case SYS_clock_getres:
        return sys_clock_getres(a0, (struct k_timespec *)a1);
    case SYS_nanosleep:
        return sys_nanosleep((const struct k_timespec *)a0,
                             (struct k_timespec *)a1);
    case SYS_clock_nanosleep:
        return sys_clock_nanosleep(a0, a1, (const struct k_timespec *)a2,
                                   (struct k_timespec *)a3);
    case SYS_getitimer:
        return sys_getitimer(a0, (void *)a1);
    case SYS_setitimer:
        return sys_setitimer(a0, (const void *)a1, (void *)a2);
    case SYS_timer_create:
        return sys_timer_create(a0, (const void *)a1, (int *)a2);
    case SYS_timer_settime:
        return sys_timer_settime(a0, a1, (const void *)a2, (void *)a3);
    case SYS_timer_gettime:
        return sys_timer_gettime(a0, (void *)a1);
    case SYS_timer_getoverrun:
        return sys_timer_getoverrun(a0);
    case SYS_timer_delete:
        return sys_timer_delete(a0);
    case SYS_times:
        return sys_times((void *)a0);
    case SYS_getrusage:
        return sys_getrusage(a0, (void *)a1);
    case SYS_kill:
        return sys_kill(a0, a1);
    case SYS_setpgid:
        return proc_setpgid((pid_t)a0, (pid_t)a1);
    case SYS_setsid:
        return proc_setsid();
    case SYS_getsid:
        return proc_getsid((pid_t)a0);
    case SYS_getrandom:
        return sys_getrandom((void *)a0, (size_t)a1, a2);
    case SYS_getpgid:
        return proc_getpgid((pid_t)a0);
    case SYS_gettid:
        return curthread->utid;
    case SYS_pipe:
        return sys_pipe2((int *)a0, 0);
    case SYS_pipe2:
        return sys_pipe2((int *)a0, a1);
    case SYS_shmget:
        return sys_shmget(a0, a1, a2);
    case SYS_shmat:
        return sys_shmat(a0, a1, a2);
    case SYS_shmdt:
        return sys_shmdt(a0);
    case SYS_shmctl:
        return sys_shmctl(a0, a1, (void *)a2);
    case SYS_semget:
        return sys_semget(a0, a1, a2);
    case SYS_semop:
        return sys_semtimedop(a0, (const void *)a1, a2, nullptr);
    case SYS_semtimedop:
        return sys_semtimedop(a0, (const void *)a1, a2,
                              (const struct k_timespec *)a3);
    case SYS_semctl:
        return sys_semctl(a0, a1, a2, a3);
    case SYS_msgget:
        return sys_msgget(a0, a1);
    case SYS_msgsnd:
        return sys_msgsnd(a0, (const void *)a1, a2, a3);
    case SYS_msgrcv:
        return sys_msgrcv(a0, (void *)a1, a2, a3, a4);
    case SYS_msgctl:
        return sys_msgctl(a0, a1, (void *)a2);
    case SYS_mq_open:
        return sys_mq_open((const char *)a0, a1, a2, (const void *)a3);
    case SYS_mq_unlink:
        return sys_mq_unlink((const char *)a0);
    case SYS_mq_timedsend:
        return sys_mq_timedsend(a0, (const void *)a1, a2, a3,
                                (const struct k_timespec *)a4);
    case SYS_mq_timedreceive:
        return sys_mq_timedreceive(a0, (void *)a1, a2, (unsigned *)a3,
                                   (const struct k_timespec *)a4);
    case SYS_mq_notify:
        return sys_mq_notify(a0, (const void *)a1);
    case SYS_mq_getsetattr:
        return sys_mq_getsetattr(a0, (const void *)a1, (void *)a2);
    case SYS_dup:
        return sys_dup(a0);
    case SYS_dup2:
        return sys_dup3(a0, a1, 0, 1);
    case SYS_dup3:
        return sys_dup3(a0, a1, a2, 0);
    case SYS_getpid:
        return curproc()->pid;
    case SYS_getppid:
        return curproc()->parent ? curproc()->parent->pid : 0;
    case SYS_sched_yield:
        thread_yield();
        return 0;
    case SYS_clone:
        return sys_clone((unsigned long)a0, (uintptr_t)a1, (int *)a2, (int *)a3,
                         (uintptr_t)a4);
    case SYS_futex:
        return sys_futex((uint32_t *)a0, a1, (uint32_t)a2, (const void *)a3,
                         (uint32_t *)a4, (uint32_t)a5);
    case SYS_set_tid_address:
        curthread->clear_tid = (uintptr_t)a0;
        return curthread->utid;
    case SYS_arch_prctl:
        return sys_arch_prctl(a0, (uintptr_t)a1);
    case SYS_fork:
        return proc_fork();
    case SYS_execve:
        return sys_execve((const char *)a0, (const char *const *)a1,
                          (const char *const *)a2);
    case SYS_execveat:
        return do_execve(a0, (const char *)a1, (const char *const *)a2,
                         (const char *const *)a3, a4);
    case SYS_sched_setscheduler:
        return sys_sched_setscheduler(a0, a1, (const struct k_sched_param *)a2,
                                      0);
    case SYS_sched_setparam:
        return sys_sched_setscheduler(a0, 0, (const struct k_sched_param *)a1,
                                      1);
    case SYS_sched_getscheduler:
        return sys_sched_get(a0, nullptr, 0);
    case SYS_sched_getparam:
        return sys_sched_get(a0, (struct k_sched_param *)a1, 1);
    case SYS_sched_get_priority_max:
        return a0 >= 0 && a0 <= 2 ? sched_get_priority_max((int)a0) : -EINVAL;
    case SYS_sched_get_priority_min:
        return a0 >= 0 && a0 <= 2 ? sched_get_priority_min((int)a0) : -EINVAL;
    case SYS_sched_rr_get_interval:
        return sys_sched_rr_get_interval(a0, (struct k_timespec *)a1);
    case SYS_sched_setaffinity:
        return sys_sched_affinity(a0, (unsigned long)a1, (uint64_t *)a2, 1);
    case SYS_sched_getaffinity:
        return sys_sched_affinity(a0, (unsigned long)a1, (uint64_t *)a2, 0);
    case SYS_getpriority:
        return sys_priority(a0, a1, 0, 0);
    case SYS_setpriority:
        return sys_priority(a0, a1, a2, 1);
    case SYS_wait4:
        return sys_wait4(a0, (int *)a1, a2, (void *)a3);
    case SYS_waitid:
        return sys_waitid(a0, a1, (struct siginfo *)a2, a3, (void *)a4);
    case SYS_exit:
        proc_thread_exit(W_EXITCODE((int)a0));
    case SYS_exit_group:
        proc_exit(W_EXITCODE((int)a0));
    default:
        return -ENOSYS;
    }
}
