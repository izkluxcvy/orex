#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <kmalloc.h>
#include <lock.h>
#include <proc.h>
#include <resource.h>
#include <signal.h>
#include <thread.h>
#include <uaccess.h>
#include <vfs.h>

static_assert(O_CLOEXEC == 02000000 && O_CLOFORK == 040000000,
              "open_to_fd_flags has these bits");

struct file *fd_peek(long fd) {
    return fd < 0 || fd >= PROC_FD_MAX ? nullptr : curproc()->fds[fd];
}

struct file *fd_get(long fd) {
    struct thread *thread = curthread;
    struct proc *proc = curproc();
    if (fd < 0 || fd >= PROC_FD_MAX || thread->nborrowed == THREAD_BORROW_MAX) {
        return nullptr;
    }
    uint64_t flags = spin_lock_irqsave(&proc->files_lock);
    struct file *file = proc->fds[fd];
    if (file) {
        file_ref(file);
        thread->borrowed[thread->nborrowed++] = file;
    }
    spin_unlock_irqrestore(&proc->files_lock, flags);
    return file;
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

#define IOV_MAX     1024
#define GATHER_MAX  512 // as the pipe guarantees
#define SCATTER_MAX 65536

struct iovec {
    void *base;
    size_t len;
};

// Checks the whole vector up front, so a bad one fails before any I/O.
static long check_iovec(const struct iovec *user_iov, long count, bool write,
                        size_t *total) {
    if (count < 0 || count > IOV_MAX) {
        return -EINVAL;
    }
    *total = 0;
    for (long i = 0; i < count; i++) {
        struct iovec part;
        if (copy_from_user(&part, &user_iov[i], sizeof(part)) != 0) {
            return -EFAULT;
        }
        if (part.len > (size_t)INT64_MAX - *total) {
            return -EINVAL;
        }
        if (uaccess_prepare(part.base, part.len, !write) != 0) {
            return -EFAULT;
        }
        *total += part.len;
    }
    return 0;
}

// One read of up to SCATTER_MAX bytes, spread over the vector.
static long read_scattered(struct file *file, const struct iovec *user_iov,
                           long count, size_t total) {
    // Read into a buffer of our own
    size_t size = total < SCATTER_MAX ? total : SCATTER_MAX;
    char *buf = kmalloc(size);
    if (!buf) {
        return -ENOMEM;
    }
    curthread->uaccess_kernel = true;
    long got = file->ops->read(file, buf, size);
    curthread->uaccess_kernel = false;

    // Copy it out, a vector at a time
    long copied = 0;
    for (long i = 0; i < count && copied < got; i++) {
        struct iovec part;
        if (copy_from_user(&part, &user_iov[i], sizeof(part)) != 0) {
            got = -EFAULT;
            break;
        }
        size_t chunk_size =
            part.len < (size_t)(got - copied) ? part.len : got - copied;
        if (copy_to_user(part.base, buf + copied, chunk_size) != 0) {
            got = -EFAULT;
            break;
        }
        copied += chunk_size;
    }
    kfree(buf);
    return got;
}

// A read or a write for each part, until one falls short.
static long transfer_each(struct file *file, const struct iovec *user_iov,
                          long count, bool write) {
    long done = 0;
    for (long i = 0; i < count; i++) {
        struct iovec part;
        long moved = 0;
        if (copy_from_user(&part, &user_iov[i], sizeof(part)) != 0) {
            moved = -EFAULT; // unmapped since it was checked
        } else if (part.len) {
            moved = write ? file->ops->write(file, part.base, part.len)
                          : file->ops->read(file, part.base, part.len);
        }
        if (moved < 0) {
            return done ? done : moved;
        }
        done += moved;
        if ((size_t)moved < part.len) {
            break;
        }
    }
    return done;
}

// Gathered into one write, so that pipes keep writes this small atomic.
static long write_gathered(struct file *file, const struct iovec *user_iov,
                           long count, size_t total) {
    char buf[GATHER_MAX];
    size_t gathered = 0;
    for (long i = 0; i < count; i++) {
        struct iovec part;
        // Read again, so another thread may have changed it: never past buf.
        if (copy_from_user(&part, &user_iov[i], sizeof(part)) != 0 ||
            part.len > total - gathered ||
            copy_from_user(buf + gathered, part.base, part.len) != 0) {
            return -EFAULT;
        }
        gathered += part.len;
    }
    if (!gathered) {
        return 0; // the vector shrank
    }
    curthread->uaccess_kernel = true;
    long written = file->ops->write(file, buf, gathered);
    curthread->uaccess_kernel = false;
    return written;
}

long sys_readv(long fd, const void *user_iov, long count) {
    // Check the descriptor and the vector
    struct file *file = fd_get_io(fd);
    if (!file || (file->flags & O_ACCMODE) == O_WRONLY) {
        return -EBADF;
    }
    size_t total;
    long err = check_iovec(user_iov, count, false, &total);
    if (err) {
        return err;
    }

    // A pipe or a terminal: one read, as a second could wait for more
    if (total && !(file->vnode && S_ISREG(file->vnode->mode))) {
        return read_scattered(file, user_iov, count, total);
    }

    // A file: read into each buffer in turn
    return transfer_each(file, user_iov, count, false);
}

long sys_writev(long fd, const void *user_iov, long count) {
    // Check the descriptor and the vector
    struct file *file = fd_get_io(fd);
    if (!file || (file->flags & O_ACCMODE) == O_RDONLY || !file->ops->write) {
        return -EBADF;
    }
    size_t total;
    long err = check_iovec(user_iov, count, true, &total);
    if (err) {
        return err;
    }

    // Write it: a socket one message, a little in one piece, more part by part
    long written;
    if (total <= GATHER_MAX) {
        written = write_gathered(file, user_iov, count, total);
    } else {
        written = transfer_each(file, user_iov, count, true);
    }

    // EPIPE means SIGPIPE too
    if (written == -EPIPE) {
        signal_send(curproc(), SIGPIPE);
    }
    return written;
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
    p->fd_flags[nfd] = (uint8_t)open_to_fd_flags(flags);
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
    int fdflags = open_to_fd_flags(flags);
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
