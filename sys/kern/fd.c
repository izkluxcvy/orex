#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <lock.h>
#include <proc.h>
#include <resource.h>
#include <signal.h>
#include <thread.h>
#include <uaccess.h>

static_assert(O_CLOEXEC == 02000000 && O_CLOFORK == 040000000,
              "fd_flags_of has these bits");
#include <vfs.h>

struct file *fd_peek(long fd) {
    return fd < 0 || fd >= PROC_FD_MAX ? nullptr : curproc()->fds[fd];
}

struct file *fd_get(long fd) {
    struct thread *t = curthread;
    struct proc *p = curproc();
    if (fd < 0 || fd >= PROC_FD_MAX || t->nborrowed == THREAD_BORROW_MAX) {
        return nullptr;
    }
    uint64_t flags = spin_lock_irqsave(&p->files_lock);
    struct file *f = p->fds[fd];
    if (f) {
        file_ref(f);
        t->borrowed[t->nborrowed++] = f;
    }
    spin_unlock_irqrestore(&p->files_lock, flags);
    return f;
}

void fd_return_borrowed() {
    struct thread *t = curthread;
    while (t->nborrowed) {
        file_unref(t->borrowed[--t->nborrowed]);
    }
}

struct file *fd_get_io(long fd) {
    struct file *f = fd_get(fd);
    return f && !(f->flags & O_PATH) ? f : nullptr;
}

int fd_install(struct file *f, long min, int fdflags) {
    struct proc *p = curproc();
    long max = (long)p->rlim[RLIMIT_NOFILE].cur;
    uint64_t flags = spin_lock_irqsave(&p->files_lock);
    for (long fd = min; fd < max && fd < PROC_FD_MAX; fd++) {
        if (!p->fds[fd]) {
            p->fds[fd] = f;
            p->fd_flags[fd] = (uint8_t)fdflags;
            spin_unlock_irqrestore(&p->files_lock, flags);
            return (int)fd;
        }
    }
    spin_unlock_irqrestore(&p->files_lock, flags);
    return -EMFILE;
}

static struct file *fd_take(struct proc *p, long fd) {
    uint64_t flags = spin_lock_irqsave(&p->files_lock);
    struct file *f = p->fds[fd];
    p->fds[fd] = nullptr;
    p->fd_flags[fd] = 0;
    spin_unlock_irqrestore(&p->files_lock, flags);
    return f;
}

static void drop(struct proc *p, struct file *f) {
    if (f->vnode && f->vnode->locks) {
        lock_release(p, f->vnode);
    }
    file_unref(f);
}

static int fd_release(struct proc *p, int fd) {
    struct file *f = fd_take(p, fd);
    if (f) {
        drop(p, f);
    }
    return f ? 0 : -EBADF;
}

void fd_close_all(struct proc *p) {
    for (int fd = 0; fd < PROC_FD_MAX; fd++) {
        if (p->fds[fd]) {
            fd_release(p, fd);
        }
    }
}

void fd_close_on_exec(struct proc *p) {
    for (int fd = 0; fd < PROC_FD_MAX; fd++) {
        if (p->fds[fd] && (p->fd_flags[fd] & FD_CLOEXEC)) {
            fd_release(p, fd);
        }
    }
}

void fd_fork(struct proc *child, struct proc *parent) {
    uint64_t flags = spin_lock_irqsave(&parent->files_lock);
    for (int fd = 0; fd < PROC_FD_MAX; fd++) {
        if (parent->fds[fd] && !(parent->fd_flags[fd] & FD_CLOFORK)) {
            child->fds[fd] = file_ref(parent->fds[fd]);
            child->fd_flags[fd] = parent->fd_flags[fd];
        }
    }
    spin_unlock_irqrestore(&parent->files_lock, flags);
}

long sys_read(long fd, void *buf, long n) {
    struct file *f = fd_get_io(fd);
    if (!f || (f->flags & O_ACCMODE) == O_WRONLY) {
        return -EBADF;
    }
    if (n < 0 || uaccess_prepare(buf, (size_t)n, 1) != 0) {
        return -EFAULT;
    }
    return f->ops->read(f, buf, (size_t)n);
}

long sys_write(long fd, const void *buf, long n) {
    struct file *f = fd_get_io(fd);
    if (!f || (f->flags & O_ACCMODE) == O_RDONLY || !f->ops->write) {
        return -EBADF;
    }
    if (n < 0 || uaccess_prepare(buf, (size_t)n, 0) != 0) {
        return -EFAULT;
    }
    long ret = f->ops->write(f, buf, (size_t)n);
    if (ret == -EPIPE) {
        signal_send(curproc(), SIGPIPE);
    }
    return ret;
}

#define IOV_MAX         1024
#define PIPE_BUF_ATOMIC 512

struct iovec {
    void *base;
    size_t len;
};

static long iov_check(const struct iovec *uiov, long count, int write,
                      size_t *total) {
    if (count < 0 || count > IOV_MAX) {
        return -EINVAL;
    }
    *total = 0;
    for (long i = 0; i < count; i++) {
        struct iovec v;
        if (copy_from_user(&v, &uiov[i], sizeof(v)) != 0) {
            return -EFAULT;
        }
        if (v.len > (size_t)INT64_MAX - *total) {
            return -EINVAL;
        }
        if (uaccess_prepare(v.base, v.len, !write) != 0) {
            return -EFAULT;
        }
        *total += v.len;
    }
    return 0;
}

long sys_readv(long fd, const void *uiov, long count) {
    struct file *f = fd_get_io(fd);
    if (!f || (f->flags & O_ACCMODE) == O_WRONLY) {
        return -EBADF;
    }
    size_t total;
    long err = iov_check(uiov, count, 0, &total);
    if (err) {
        return err;
    }
    const struct iovec *iov = uiov;
    long done = 0;
    for (long i = 0; i < count; i++) {
        struct iovec v;
        if (copy_from_user(&v, &iov[i], sizeof(v)) != 0) {
            return done ? done : -EFAULT;
        }
        long n = v.len ? f->ops->read(f, v.base, v.len) : 0;
        if (n < 0) {
            return done ? done : n;
        }
        done += n;
        if ((size_t)n < v.len) {
            break;
        }
    }
    return done;
}

long sys_writev(long fd, const void *uiov, long count) {
    struct file *f = fd_get_io(fd);
    if (!f || (f->flags & O_ACCMODE) == O_RDONLY || !f->ops->write) {
        return -EBADF;
    }
    size_t total;
    long err = iov_check(uiov, count, 1, &total);
    if (err) {
        return err;
    }
    const struct iovec *iov = uiov;
    long done;

    if (total <= PIPE_BUF_ATOMIC) {
        char buf[PIPE_BUF_ATOMIC];
        size_t at = 0;
        for (long i = 0; i < count; i++) {
            struct iovec v;
            if (copy_from_user(&v, &iov[i], sizeof(v)) != 0 ||
                v.len > total - at ||
                copy_from_user(buf + at, v.base, v.len) != 0) {
                return -EFAULT;
            }
            at += v.len;
        }
        curthread->uaccess_kernel = 1;
        done = at ? f->ops->write(f, buf, at) : 0;
        curthread->uaccess_kernel = 0;
    } else {
        done = 0;
        for (long i = 0; i < count; i++) {
            struct iovec v;
            if (copy_from_user(&v, &iov[i], sizeof(v)) != 0) {
                done = done ? done : -EFAULT;
                break;
            }
            long n = v.len ? f->ops->write(f, v.base, v.len) : 0;
            if (n < 0) {
                done = done ? done : n;
                break;
            }
            done += n;
            if ((size_t)n < v.len) {
                break;
            }
        }
    }
    if (done == -EPIPE) {
        signal_send(curproc(), SIGPIPE);
    }
    return done;
}

static struct vnode *positional(struct file *f, long off, long *err) {
    struct vnode *vn = f->vnode;
    if (vn && S_ISDIR(vn->mode)) {
        *err = -EISDIR;
    } else if (!vn || !S_ISREG(vn->mode)) {
        *err = -ESPIPE;
    } else if (off < 0) {
        *err = -EINVAL;
    } else {
        return vn;
    }
    return nullptr;
}

static long block_at(struct file *f, void *buf, long n, long off, int write) {
    if (off < 0 || n < 0) {
        return -EINVAL;
    }
    long saved = f->offset;
    f->offset = off;
    long r = write ? f->ops->write(f, buf, (size_t)n)
                   : f->ops->read(f, buf, (size_t)n);
    f->offset = saved;
    return r;
}

static int is_block(struct file *f) {
    return f->vnode && S_ISBLK(f->vnode->mode) && f->ops->size;
}

long sys_pread64(long fd, void *buf, long n, long off) {
    struct file *f = fd_get_io(fd);
    long err;
    if (!f || (f->flags & O_ACCMODE) == O_WRONLY) {
        return -EBADF;
    }
    if (is_block(f)) {
        return block_at(f, buf, n, off, 0);
    }
    struct vnode *vn = positional(f, off, &err);
    if (!vn) {
        return err;
    }
    if (n < 0 || uaccess_prepare(buf, (size_t)n, 1) != 0) {
        return -EFAULT;
    }
    long got = vnode_read_user(vn, buf, (size_t)n, (uint64_t)off);
    if (got > 0) {
        vfs_accessed(vn);
    }
    return got;
}

long sys_pwrite64(long fd, const void *buf, long n, long off) {
    struct file *f = fd_get_io(fd);
    long err;
    if (!f || (f->flags & O_ACCMODE) == O_RDONLY) {
        return -EBADF;
    }
    if (is_block(f)) {
        return block_at(f, (void *)buf, n, off, 1);
    }
    struct vnode *vn = positional(f, off, &err);
    if (!vn) {
        return err;
    }
    if (n < 0 || uaccess_prepare(buf, (size_t)n, 0) != 0) {
        return -EFAULT;
    }
    return vnode_write_user(vn, buf, (size_t)n, (uint64_t)off);
}

long sys_lseek(long fd, long offset, long whence) {
    struct file *f = fd_get_io(fd);
    return f ? vfs_lseek(f, offset, (int)whence) : -EBADF;
}

#define FIONCLEX 0x5450
#define FIOCLEX  0x5451
#define FIONBIO  0x5421

long sys_ioctl(long fd, long req, void *arg) {
    struct file *f = fd_get_io(fd);
    if (!f) {
        return -EBADF;
    }
    if (req == FIOCLEX || req == FIONCLEX) {
        curproc()->fd_flags[fd] =
            (uint8_t)(req == FIOCLEX ? curproc()->fd_flags[fd] | FD_CLOEXEC
                                     : curproc()->fd_flags[fd] & ~FD_CLOEXEC);
        return 0;
    }
    if (req == FIONBIO) {
        int on;
        if (copy_from_user(&on, arg, sizeof(on))) {
            return -EFAULT;
        }
        f->flags = on ? f->flags | O_NONBLOCK : f->flags & ~O_NONBLOCK;
        return 0;
    }
    return f->ops->ioctl ? f->ops->ioctl(f, (unsigned long)req, arg) : -ENOTTY;
}

long sys_fsync(long fd) {
    struct file *f = fd_get_io(fd);
    if (!f) {
        return -EBADF;
    }
    return f->vnode ? vfs_fsync(f->vnode) : -EINVAL;
}

long sys_close(long fd) {
    if (fd < 0 || fd >= PROC_FD_MAX) {
        return -EBADF;
    }
    return fd_release(curproc(), (int)fd);
}

long sys_dup(long fd) {
    struct file *f = fd_get(fd);
    if (!f) {
        return -EBADF;
    }
    int nfd = fd_install(file_ref(f), 0, 0);
    if (nfd < 0) {
        file_unref(f);
    }
    return nfd;
}

long sys_dup3(long fd, long nfd, long flags, int allow_same) {
    struct file *f = fd_get(fd);
    if (!f || nfd < 0 || nfd >= PROC_FD_MAX ||
        (uint64_t)nfd >= curproc()->rlim[RLIMIT_NOFILE].cur) {
        return -EBADF;
    }
    if (fd == nfd) {
        return allow_same ? nfd : -EINVAL;
    }
    if (flags & ~(long)(O_CLOEXEC | O_CLOFORK)) {
        return -EINVAL;
    }
    struct proc *p = curproc();
    file_ref(f);
    uint64_t lf = spin_lock_irqsave(&p->files_lock);
    struct file *old = p->fds[nfd];
    p->fds[nfd] = f;
    p->fd_flags[nfd] = (uint8_t)fd_flags_of(flags);
    spin_unlock_irqrestore(&p->files_lock, lf);
    if (old) {
        drop(p, old);
    }
    return nfd;
}

long sys_flock(long fd, long op) {
    struct file *f = fd_get(fd);
    if (!f || (f->flags & O_PATH)) {
        return -EBADF;
    }
    return lock_flock(f, (int)op);
}

long sys_fcntl(long fd, long cmd, long arg) {
    struct proc *p = curproc();
    struct file *f = fd_get(fd);
    if (!f) {
        return -EBADF;
    }
    switch (cmd) {
    case F_DUPFD:
    case F_DUPFD_CLOEXEC:
    case F_DUPFD_CLOFORK: {
        if (arg < 0 || arg >= PROC_FD_MAX ||
            (uint64_t)arg >= p->rlim[RLIMIT_NOFILE].cur) {
            return -EINVAL;
        }
        int nfd = fd_install(file_ref(f), arg,
                             cmd == F_DUPFD_CLOEXEC   ? FD_CLOEXEC
                             : cmd == F_DUPFD_CLOFORK ? FD_CLOFORK
                                                      : 0);
        if (nfd < 0) {
            file_unref(f);
        }
        return nfd;
    }
    case F_GETFD:
        return p->fd_flags[fd];
    case F_SETFD:
        p->fd_flags[fd] = (uint8_t)(arg & (FD_CLOEXEC | FD_CLOFORK));
        return 0;
    case F_GETFL:
        return f->flags;
    case F_SETFL:
        if (f->flags & O_PATH) {
            return -EBADF;
        }
        f->flags = (f->flags & ~O_SETTABLE) | ((int)arg & O_SETTABLE);
        return 0;
    case F_GETLK:
    case F_SETLK:
    case F_SETLKW:
    case F_OFD_GETLK:
    case F_OFD_SETLK:
    case F_OFD_SETLKW:
        if (f->flags & O_PATH) {
            return -EBADF;
        }
        return lock_fcntl(f, cmd, (struct flock *)arg);
    default:
        return -EINVAL;
    }
}

long sys_pipe2(int *ufds, long flags) {
    if (flags & ~(long)(O_CLOEXEC | O_CLOFORK | O_NONBLOCK)) {
        return -EINVAL;
    }
    struct file *ends[2];
    int err = pipe_create(ends);
    if (err) {
        return err;
    }
    int fdflags = fd_flags_of(flags);
    for (int i = 0; i < 2; i++) {
        ends[i]->flags |= (int)(flags & O_NONBLOCK);
    }

    int fds[2] = {fd_install(ends[0], 0, fdflags), -1};
    if (fds[0] >= 0) {
        fds[1] = fd_install(ends[1], 0, fdflags);
    }
    if (fds[1] < 0 || copy_to_user(ufds, fds, sizeof(fds)) != 0) {
        struct proc *p = curproc();
        for (int i = 0; i < 2; i++) {
            if (fds[i] >= 0) {
                fd_take(p, fds[i]);
            }
            file_unref(ends[i]);
        }
        return fds[1] < 0 ? -EMFILE : -EFAULT;
    }
    return 0;
}
