#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <kmalloc.h>
#include <memcpy.h>
#include <memset.h>
#include <mutex.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

#define PIPE_SIZE 65536
#define PIPE_BUF  512 // writes up to this size are atomic

// head and len change under sched_lock; the bytes between are copied with it
// dropped, one reader and one writer at a time, each in the part of the ring
// that is its own.
struct pipe {
    char buf[PIPE_SIZE];
    size_t head, len;
    struct mutex read_lock, write_lock;
    int reader_count, writer_count;
    unsigned reader_open_count, writer_open_count; // FIFO opens wait for these
    struct waitq can_read, can_write;
    struct vnode *fifo; // the FIFO it belongs to, if named
};

static bool is_reader(struct file *file) {
    return (file->flags & O_ACCMODE) != O_WRONLY;
}
static bool is_writer(struct file *file) {
    return (file->flags & O_ACCMODE) != O_RDONLY;
}

static void wake(struct waitq *wait_queue) {
    waitq_wakeup_all(wait_queue);
    poll_wakeup();
}

// Until there is something, or no one to write it; 0 to go on, with sched_lock
// held.
static long wait_for_data(struct file *file, struct pipe *pipe,
                          uint64_t *flags) {
    bool is_interrupted = false;
    while (pipe->len == 0 && pipe->writer_count > 0) {
        if (is_interrupted || (file->flags & O_NONBLOCK)) {
            spin_unlock_irqrestore(&sched_lock, *flags);
            return is_interrupted ? -ERESTARTSYS : -EAGAIN;
        }
        is_interrupted = waitq_sleep_intr(&pipe->can_read) != 0;
    }
    return 0;
}

// The same, and with read_lock too: the bytes there are then this reader's.
static long begin_read(struct file *file, struct pipe *pipe, uint64_t *flags) {
    while (1) {
        *flags = spin_lock_irqsave(&sched_lock);
        long err = wait_for_data(file, pipe, flags);
        if (err) {
            return err;
        }
        spin_unlock_irqrestore(&sched_lock, *flags); // a mutex may sleep
        mutex_lock(&pipe->read_lock);
        *flags = spin_lock_irqsave(&sched_lock);
        if (pipe->len || !pipe->writer_count) {
            return 0;
        }
        spin_unlock_irqrestore(&sched_lock, *flags);
        mutex_unlock(&pipe->read_lock); // another reader got there first
    }
}

// Bytes of the ring from head on, in one piece or, around its end, two; how
// many it copied.
static size_t copy_out(struct pipe *pipe, size_t head, char *user_buf,
                       size_t count) {
    size_t copied = 0;
    while (copied < count) {
        size_t chunk = PIPE_SIZE - head < count - copied ? PIPE_SIZE - head
                                                         : count - copied;
        if (copy_to_user(user_buf + copied, pipe->buf + head, chunk) != 0) {
            break;
        }
        head = (head + chunk) % PIPE_SIZE;
        copied += chunk;
    }
    return copied;
}

static long pipe_read(struct file *file, void *user_buf, size_t size) {
    struct pipe *pipe = file->data;
    if (size == 0) {
        return 0;
    }

    // Wait for data, and for our turn to read
    uint64_t flags;
    long err = begin_read(file, pipe, &flags);
    if (err) {
        return err;
    }

    // Work out the range to read
    size_t head = pipe->head, available = pipe->len < size ? pipe->len : size;
    spin_unlock_irqrestore(&sched_lock, flags);

    // Copy it out, unlocked
    size_t copied = copy_out(pipe, head, user_buf, available);

    // Account for it; wake writers
    flags = spin_lock_irqsave(&sched_lock);
    pipe->head = (pipe->head + copied) % PIPE_SIZE;
    pipe->len -= copied;
    if (copied) {
        wake(&pipe->can_write);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    mutex_unlock(&pipe->read_lock);
    if (available && !copied) {
        return -EFAULT;
    }
    return copied; // 0 once every writer is gone
}

// Room for wanted, or no one to read; 0 to go on, with sched_lock held.
static long wait_for_room(struct file *file, struct pipe *pipe, size_t wanted,
                          uint64_t *flags) {
    bool is_interrupted = false;
    while (pipe->reader_count > 0 && PIPE_SIZE - pipe->len < wanted) {
        if (is_interrupted || (file->flags & O_NONBLOCK)) {
            spin_unlock_irqrestore(&sched_lock, *flags);
            return is_interrupted ? -ERESTARTSYS : -EAGAIN;
        }
        is_interrupted = waitq_sleep_intr(&pipe->can_write) != 0;
    }
    if (pipe->reader_count == 0) {
        spin_unlock_irqrestore(&sched_lock, *flags);
        return -EPIPE;
    }
    return 0;
}

// The same, and with write_lock too: the room there is then this writer's.
static long begin_write(struct file *file, struct pipe *pipe, size_t wanted,
                        uint64_t *flags) {
    while (1) {
        *flags = spin_lock_irqsave(&sched_lock);
        long err = wait_for_room(file, pipe, wanted, flags);
        if (err) {
            return err;
        }
        spin_unlock_irqrestore(&sched_lock, *flags); // a mutex may sleep
        mutex_lock(&pipe->write_lock);
        *flags = spin_lock_irqsave(&sched_lock);
        if (pipe->reader_count && PIPE_SIZE - pipe->len >= wanted) {
            return 0;
        }
        bool has_readers = pipe->reader_count > 0;
        spin_unlock_irqrestore(&sched_lock, *flags);
        mutex_unlock(&pipe->write_lock);
        if (!has_readers) {
            return -EPIPE; // the last one closed meanwhile
        }
    } // else another writer took the room
}

static size_t copy_in(struct pipe *pipe, size_t tail, const char *user_buf,
                      size_t count) {
    size_t copied = 0;
    while (copied < count) {
        size_t chunk = PIPE_SIZE - tail < count - copied ? PIPE_SIZE - tail
                                                         : count - copied;
        if (copy_from_user(pipe->buf + tail, user_buf + copied, chunk) != 0) {
            break;
        }
        tail = (tail + chunk) % PIPE_SIZE;
        copied += chunk;
    }
    return copied;
}

// All of it unless interrupted; up to PIPE_BUF in one piece, never mixed with
// another's.
static long pipe_write(struct file *file, const void *user_buf, size_t size) {
    struct pipe *pipe = file->data;
    size_t written = 0;
    long err = 0;
    while (written < size) {
        // Wait for room, and for our turn to write
        size_t left = size - written;
        size_t wanted = left <= PIPE_BUF ? left : 1;
        uint64_t flags;
        if ((err = begin_write(file, pipe, wanted, &flags)) != 0) {
            break;
        }

        // Work out where, and how much
        size_t tail = (pipe->head + pipe->len) % PIPE_SIZE;
        size_t room = PIPE_SIZE - pipe->len;
        size_t count = room < left ? room : left;
        spin_unlock_irqrestore(&sched_lock, flags);

        // Copy it in, unlocked
        size_t copied =
            copy_in(pipe, tail, (const char *)user_buf + written, count);

        // Account for it; wake readers
        flags = spin_lock_irqsave(&sched_lock);
        pipe->len += copied;
        if (copied) {
            wake(&pipe->can_read);
        }
        spin_unlock_irqrestore(&sched_lock, flags);
        mutex_unlock(&pipe->write_lock);
        written += copied;
        if (copied < count) {
            err = -EFAULT;
            break;
        }
    }
    return written ? (long)written : err;
}

static int pipe_poll(struct file *file) {
    struct pipe *pipe = file->data;
    int events = 0;
    if (is_reader(file)) {
        if (pipe->len) {
            events |= POLLIN;
        }
        if (!pipe->writer_count && pipe->writer_open_count) {
            events |= POLLHUP; // not for a FIFO no writer has opened yet
        }
    }
    if (is_writer(file)) {
        if (!pipe->reader_count) {
            events |= POLLERR;
        } else if (PIPE_SIZE - pipe->len >= PIPE_BUF) {
            events |= POLLOUT;
        }
    }
    return events;
}

static void pipe_close(struct file *file) {
    struct pipe *pipe = file->data;
    uint64_t flags = spin_lock_irqsave(&sched_lock);

    // Drop one end; wake the other side
    if (is_reader(file)) {
        pipe->reader_count--;
        wake(&pipe->can_write);
    }
    if (is_writer(file)) {
        pipe->writer_count--;
        wake(&pipe->can_read);
    }

    // Both gone: free it
    bool is_last = (pipe->reader_count == 0 && pipe->writer_count == 0);
    if (is_last && pipe->fifo) {
        // what was left in it is gone, as POSIX says
        pipe->fifo->fifo = nullptr;
    }

    spin_unlock_irqrestore(&sched_lock, flags);
    if (is_last) {
        kfree(pipe);
    }
}

static const struct file_ops pipe_ops = {
    .read = pipe_read,
    .write = pipe_write,
    .poll = pipe_poll,
    .close = pipe_close,
};

static struct pipe *make_pipe() {
    struct pipe *pipe = kmalloc(sizeof(*pipe));
    if (pipe) {
        memset(pipe, 0, sizeof(*pipe));
        mutex_init(&pipe->read_lock);
        mutex_init(&pipe->write_lock);
        waitq_init(&pipe->can_read);
        waitq_init(&pipe->can_write);
    }
    return pipe;
}

int pipe_create(struct file *out[2]) {
    struct pipe *pipe = make_pipe();
    if (!pipe) {
        return -ENOMEM;
    }
    pipe->reader_count = pipe->writer_count = 1;
    pipe->reader_open_count = pipe->writer_open_count = 1;

    out[0] = file_create(&pipe_ops, O_RDONLY, pipe);
    out[1] = file_create(&pipe_ops, O_WRONLY, pipe);
    if (!out[0] || !out[1]) {
        kfree(out[0]);
        kfree(out[1]);
        kfree(pipe);
        return -ENOMEM;
    }
    return 0;
}

static void add_ends(struct pipe *pipe, int access) {
    if (access != O_WRONLY) {
        pipe->reader_count++;
        pipe->reader_open_count++;
        wake(&pipe->can_write);
    }
    if (access != O_RDONLY) {
        pipe->writer_count++;
        pipe->writer_open_count++;
        wake(&pipe->can_read);
    }
}

static void remove_ends(struct pipe *pipe, int access) {
    if (access != O_WRONLY) {
        pipe->reader_count--;
    }
    if (access != O_RDONLY) {
        pipe->writer_count--;
    }
}

// Until the other end is open, or was: whoever opened it may have closed it
// again since.
static int wait_for_other_end(struct pipe *pipe, bool is_reading) {
    int *other_count = is_reading ? &pipe->writer_count : &pipe->reader_count;
    unsigned *open_count =
        is_reading ? &pipe->writer_open_count : &pipe->reader_open_count;
    struct waitq *wait_queue = is_reading ? &pipe->can_read : &pipe->can_write;
    unsigned count_before = *open_count;
    while (!*other_count && *open_count == count_before) {
        if (waitq_sleep_intr(wait_queue) != 0) {
            return -ERESTARTSYS;
        }
    }
    return 0;
}

// Opening one end waits for the other, unless O_NONBLOCK or O_RDWR.
int fifo_open(struct vnode *vnode, int flags, struct file **out) {
    // Make a pipe in case it has none, and a file
    struct pipe *new_pipe = make_pipe();
    struct file *file = file_create(&pipe_ops, flags, nullptr);
    if (!new_pipe || !file) {
        kfree(new_pipe);
        kfree(file);
        return -ENOMEM;
    }

    // Use the vnode's pipe
    uint64_t lock_flags = spin_lock_irqsave(&sched_lock);
    if (!vnode->fifo) {
        vnode->fifo = new_pipe;
        new_pipe->fifo = vnode;
        new_pipe = nullptr;
    }
    struct pipe *pipe = vnode->fifo;
    file->data = pipe;

    // Add our end; wait for the other
    int access = flags & O_ACCMODE, err = 0;
    bool nonblock = flags & O_NONBLOCK;
    if (nonblock && access == O_WRONLY && !pipe->reader_count) {
        err = -ENXIO;
    } else {
        add_ends(pipe, access);
        if (!nonblock && access != O_RDWR) {
            err = wait_for_other_end(pipe, access == O_RDONLY);
        }
        if (err) {
            remove_ends(pipe, access); // interrupted: as if it had never opened
        }
    }

    // Failed, and no one else has it open: the pipe goes
    bool is_unused = err && !pipe->reader_count && !pipe->writer_count;
    if (is_unused) {
        vnode->fifo = nullptr;
    }
    spin_unlock_irqrestore(&sched_lock, lock_flags);

    // Free what was not needed; the file
    kfree(new_pipe);
    if (is_unused) {
        kfree(pipe);
    }
    if (err) {
        kfree(file);
        return err;
    }
    file->vnode = vnode_ref(vnode);
    *out = file;
    return 0;
}
