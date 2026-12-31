#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <kmalloc.h>
#include <lock.h>
#include <proc.h>
#include <resource.h>
#include <signal.h>
#include <socket.h>
#include <thread.h>
#include <uaccess.h>
#include <vfs.h>

static_assert(O_CLOEXEC == 02000000 && O_CLOFORK == 040000000,
              "open_to_fd_flags has these bits");

// With sched_lock held nothing can close it under us, so no reference.
struct file *fd_peek(long fd) {
    return fd < 0 || fd >= PROC_FD_MAX ? nullptr : curproc()->fds[fd];
}

// Another thread may close fd while this one uses the file, so the syscall
// holds a reference until it returns.
struct file *fd_get(long fd) {
    struct thread *thread = curthread;
    struct proc *proc = curproc();
    if (fd < 0 || fd >= PROC_FD_MAX ||
        thread->borrowed_count == MAX_BORROWED_FILES) {
        return nullptr;
    }
    uint64_t flags = spin_lock_irqsave(&proc->files_lock);
    struct file *file = proc->fds[fd];
    if (file) {
        file_ref(file);
        thread->borrowed[thread->borrowed_count++] = file;
    }
    spin_unlock_irqrestore(&proc->files_lock, flags);
    return file;
}

void fd_return_borrowed() {
    struct thread *thread = curthread;
    while (thread->borrowed_count) {
        file_unref(thread->borrowed[--thread->borrowed_count]);
    }
}

struct file *fd_get_io(long fd) {
    struct file *file = fd_get(fd);
    return file && !(file->flags & O_PATH) ? file : nullptr;
}

int fd_install(struct file *file, long min_fd, int fd_flags) {
    struct proc *proc = curproc();
    long limit = proc->limits[RLIMIT_NOFILE].cur;
    uint64_t flags = spin_lock_irqsave(&proc->files_lock);
    for (long fd = min_fd; fd < limit && fd < PROC_FD_MAX; fd++) {
        if (!proc->fds[fd]) {
            proc->fds[fd] = file;
            proc->fd_flags[fd] = fd_flags;
            spin_unlock_irqrestore(&proc->files_lock, flags);
            return fd;
        }
    }
    spin_unlock_irqrestore(&proc->files_lock, flags);
    return -EMFILE;
}

// What was at fd, taken out of the table; null if nothing.
static struct file *fd_take(struct proc *proc, int fd) {
    uint64_t flags = spin_lock_irqsave(&proc->files_lock);
    struct file *file = proc->fds[fd];
    proc->fds[fd] = nullptr;
    proc->fd_flags[fd] = 0;
    spin_unlock_irqrestore(&proc->files_lock, flags);
    return file;
}

static void drop_file(struct proc *proc, struct file *file) {
    if (file->vnode && file->vnode->locks) {
        lock_release_process(proc, file->vnode);
    }
    file_unref(file);
}

static int fd_release(struct proc *proc, int fd) {
    struct file *file = fd_take(proc, fd);
    if (file) {
        drop_file(proc, file);
    }
    return file ? 0 : -EBADF;
}

void fd_close_all(struct proc *proc) {
    for (int fd = 0; fd < PROC_FD_MAX; fd++) {
        if (proc->fds[fd]) {
            fd_release(proc, fd);
        }
    }
}

void fd_close_on_exec(struct proc *proc) {
    for (int fd = 0; fd < PROC_FD_MAX; fd++) {
        if (proc->fds[fd] && (proc->fd_flags[fd] & FD_CLOEXEC)) {
            fd_release(proc, fd);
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

long sys_read(long fd, void *buf, long size) {
    struct file *file = fd_get_io(fd);
    if (!file || (file->flags & O_ACCMODE) == O_WRONLY) {
        return -EBADF;
    }
    if (size < 0 || uaccess_fault_in(buf, size, true) != 0) {
        return -EFAULT;
    }
    return file->ops->read(file, buf, size);
}

long sys_write(long fd, const void *buf, long size) {
    struct file *file = fd_get_io(fd);
    if (!file || (file->flags & O_ACCMODE) == O_RDONLY || !file->ops->write) {
        return -EBADF;
    }
    if (size < 0 || uaccess_fault_in(buf, size, false) != 0) {
        return -EFAULT;
    }
    long written = file->ops->write(file, buf, size);
    if (written == -EPIPE) {
        signal_send(curproc(), SIGPIPE);
    }
    return written;
}

#define IOV_MAX     1024
#define GATHER_MAX  512 // as the pipe guarantees
#define SCATTER_MAX 65536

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
        if (uaccess_fault_in(part.base, part.len, !write) != 0) {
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

    // A socket
    if (file_is_socket(file)) {
        return total ? socket_readv(file, user_iov, count) : 0;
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
    if (file_is_socket(file)) {
        written = total ? socket_writev(file, user_iov, count) : 0;
    } else if (total <= GATHER_MAX) {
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

// Regular files only; the file offset is left alone.
static struct vnode *get_seekable_vnode(struct file *file, long offset,
                                        long *err) {
    struct vnode *vnode = file->vnode;
    if (vnode && S_ISDIR(vnode->mode)) {
        *err = -EISDIR;
    } else if (!vnode || !S_ISREG(vnode->mode)) {
        *err = -ESPIPE; // pipes, terminals and other devices
    } else if (offset < 0) {
        *err = -EINVAL;
    } else {
        return vnode;
    }
    return nullptr;
}

// A disk's node: its file's own read or write, through a copy of the file with
// that offset.
static long transfer_block_at(struct file *file, void *buf, long size,
                              long offset, bool write) {
    if (offset < 0 || size < 0) {
        return -EINVAL;
    }
    // file's own offset is left alone, whoever else uses it now
    struct file copy = *file;
    copy.offset = offset;
    return write ? copy.ops->write(&copy, buf, size)
                 : copy.ops->read(&copy, buf, size);
}

static bool is_block_device(struct file *file) {
    return file->vnode && S_ISBLK(file->vnode->mode) && file->ops->size;
}

long sys_pread64(long fd, void *buf, long size, long offset) {
    // Get a file we may read
    struct file *file = fd_get_io(fd);
    long err;
    if (!file || (file->flags & O_ACCMODE) == O_WRONLY) {
        return -EBADF;
    }
    if (is_block_device(file)) {
        return transfer_block_at(file, buf, size, offset, false);
    }

    // Read there; leave the file's own offset alone
    struct vnode *vnode = get_seekable_vnode(file, offset, &err);
    if (!vnode) {
        return err;
    }
    if (size < 0 || uaccess_fault_in(buf, size, true) != 0) {
        return -EFAULT;
    }
    long got = vnode_read_user(vnode, buf, size, offset);
    if (got > 0) {
        vfs_touch_atime(vnode);
    }
    return got;
}

long sys_pwrite64(long fd, const void *buf, long size, long offset) {
    // Get a file we may write
    struct file *file = fd_get_io(fd);
    long err;
    if (!file || (file->flags & O_ACCMODE) == O_RDONLY) {
        return -EBADF;
    }
    if (is_block_device(file)) {
        return transfer_block_at(file, (void *)buf, size, offset, true);
    }

    // Write there; leave the file's own offset alone
    struct vnode *vnode = get_seekable_vnode(file, offset, &err);
    if (!vnode) {
        return err;
    }
    if (size < 0 || uaccess_fault_in(buf, size, false) != 0) {
        return -EFAULT;
    }
    // POSIX: the offset holds even with O_APPEND, unlike Linux.
    return vnode_write_user(vnode, buf, size, offset);
}

long sys_lseek(long fd, long offset, long whence) {
    struct file *file = fd_get_io(fd);
    return file ? vfs_lseek(file, offset, whence) : -EBADF;
}

#define FIONCLEX 0x5450
#define FIOCLEX  0x5451
#define FIONBIO  0x5421

long sys_ioctl(long fd, long request, void *arg) {
    struct file *file = fd_get_io(fd);
    if (!file) {
        return -EBADF;
    }
    // Those for any file: F_SETFD's and F_SETFL's, as ioctls.
    if (request == FIOCLEX || request == FIONCLEX) {
        curproc()->fd_flags[fd] = request == FIOCLEX
                                      ? curproc()->fd_flags[fd] | FD_CLOEXEC
                                      : curproc()->fd_flags[fd] & ~FD_CLOEXEC;
        return 0;
    }
    if (request == FIONBIO) {
        int is_on;
        if (copy_from_user(&is_on, arg, sizeof is_on)) {
            return -EFAULT;
        }
        file->flags =
            is_on ? file->flags | O_NONBLOCK : file->flags & ~O_NONBLOCK;
        return 0;
    }

    // Else call the file's own
    return file->ops->ioctl ? file->ops->ioctl(file, request, arg) : -ENOTTY;
}

long sys_fsync(long fd) {
    struct file *file = fd_get_io(fd);
    if (!file) {
        return -EBADF;
    }
    return file->vnode ? vfs_fsync(file->vnode) : -EINVAL;
}

long sys_close(long fd) {
    if (fd < 0 || fd >= PROC_FD_MAX) {
        return -EBADF;
    }
    return fd_release(curproc(), fd);
}

// Another descriptor for the file, at or above min_fd.
static long dup_from(struct file *file, long min_fd, int fd_flags) {
    int new_fd = fd_install(file_ref(file), min_fd, fd_flags);
    if (new_fd < 0) {
        file_unref(file);
    }
    return new_fd;
}

long sys_dup(long fd) {
    struct file *file = fd_get(fd);
    return file ? dup_from(file, 0, 0) : -EBADF;
}

// dup2 allows fd == new_fd and dup3 does not; both close new_fd first.
long sys_dup3(long fd, long new_fd, long flags, bool allow_same) {
    struct file *file = fd_get(fd);
    if (!file || new_fd < 0 || new_fd >= PROC_FD_MAX ||
        (uint64_t)new_fd >= curproc()->limits[RLIMIT_NOFILE].cur) {
        return -EBADF;
    }
    if (fd == new_fd) {
        return allow_same ? new_fd : -EINVAL;
    }
    if (flags & ~(long)(O_CLOEXEC | O_CLOFORK)) {
        return -EINVAL;
    }

    // A reference for the table to keep
    struct proc *proc = curproc();
    file_ref(file);

    // Put it in new_fd; close what was there
    uint64_t lock_flags = spin_lock_irqsave(&proc->files_lock);
    struct file *old = proc->fds[new_fd];
    proc->fds[new_fd] = file; // atomically, as POSIX asks of dup2
    proc->fd_flags[new_fd] = open_to_fd_flags(flags);
    spin_unlock_irqrestore(&proc->files_lock, lock_flags);
    if (old) {
        drop_file(proc, old);
    }
    return new_fd;
}

// BSD's flock, which Linux has too: not fcntl's, as it does not ask how the
// file was opened.
long sys_flock(long fd, long operation) {
    struct file *file = fd_get(fd);
    if (!file || (file->flags & O_PATH)) {
        return -EBADF;
    }
    return lock_run_flock(file, operation);
}

// fcntl's locks. Another thread may have closed fd meanwhile: its close missed
// this lock, which would then stay for good.
static long lock_fd(struct proc *proc, long fd, struct file *file, long cmd,
                    struct flock *user_lock) {
    long error = lock_run_fcntl(file, cmd, user_lock);
    if (!error) {
        uint64_t flags = spin_lock_irqsave(&proc->files_lock);
        bool is_closed = proc->fds[fd] != file;
        spin_unlock_irqrestore(&proc->files_lock, flags);
        if (is_closed) {
            lock_release_process(proc, file->vnode);
        }
    }
    return error;
}

long sys_fcntl(long fd, long cmd, long arg) {
    struct proc *proc = curproc();
    struct file *file = fd_get(fd);
    if (!file) {
        return -EBADF;
    }
    switch (cmd) {
    case F_DUPFD:
    case F_DUPFD_CLOEXEC:
    case F_DUPFD_CLOFORK: {
        if (arg < 0 || arg >= PROC_FD_MAX ||
            (uint64_t)arg >= proc->limits[RLIMIT_NOFILE].cur) {
            return -EINVAL;
        }
        int fd_flags = cmd == F_DUPFD_CLOEXEC   ? FD_CLOEXEC
                       : cmd == F_DUPFD_CLOFORK ? FD_CLOFORK
                                                : 0;
        return dup_from(file, arg, fd_flags);
    }
    case F_GETFD:
        return proc->fd_flags[fd];
    case F_SETFD:
        proc->fd_flags[fd] = arg & (FD_CLOEXEC | FD_CLOFORK);
        return 0;
    case F_GETFL:
        return file->flags;
    case F_SETFL:
        if (file->flags & O_PATH) {
            return -EBADF;
        }
        file->flags = (file->flags & ~O_SETTABLE) | ((int)arg & O_SETTABLE);
        return 0;
    case F_GETLK:
    case F_SETLK:
    case F_SETLKW:
    case F_OFD_GETLK:
    case F_OFD_SETLK:
    case F_OFD_SETLKW:
        if (file->flags & O_PATH) {
            return -EBADF;
        }
        return lock_fd(proc, fd, file, cmd, (struct flock *)arg);
    default:
        return -EINVAL;
    }
}

long sys_pipe2(int *user_fds, long flags) {
    // Check the flags; make the pipe
    if (flags & ~(long)(O_CLOEXEC | O_CLOFORK | O_NONBLOCK)) {
        return -EINVAL;
    }
    struct file *ends[2];
    int err = pipe_create(ends);
    if (err) {
        return err;
    }

    // Install two descriptors; copy them out
    int fd_flags = open_to_fd_flags(flags);
    for (int i = 0; i < 2; i++) {
        ends[i]->flags |= (int)(flags & O_NONBLOCK);
    }

    int fds[2] = {fd_install(ends[0], 0, fd_flags), -1};
    if (fds[0] >= 0) {
        fds[1] = fd_install(ends[1], 0, fd_flags);
    }
    if (fds[1] < 0 || copy_to_user(user_fds, fds, sizeof(fds)) != 0) {
        struct proc *proc = curproc();
        for (int i = 0; i < 2; i++) {
            if (fds[i] >= 0) {
                fd_take(proc, fds[i]); // ours still: nobody else can know it
            }
            file_unref(ends[i]);
        }
        return fds[1] < 0 ? -EMFILE : -EFAULT;
    }
    return 0;
}
