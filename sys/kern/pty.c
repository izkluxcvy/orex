#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <ktime.h>
#include <proc.h>
#include <pty.h>
#include <sched.h>
#include <spinlock.h>
#include <tty.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

// Pseudo-terminals: the slave is an ordinary tty whose output the master
// reads, and whose input is what the master writes.

struct pty {
    struct tty tty; // the slave's side
    // what the slave wrote, for the master to read: a ring
    char output[TTY_BUF_SIZE];
    size_t output_head, output_len;
    struct waitq master_readers;
    int slave_count; // files open on the slave
    bool is_used;
    bool is_master_open;
    bool had_slave;          // it was opened, once at least
    bool is_locked;          // the slave cannot be opened before unlockpt
    uint32_t uid, gid, mode; // the slave's node's
};

static struct pty ptys[PTY_MAX];

static void wake(struct waitq *waitq) {
    waitq_wakeup_all(waitq);
    poll_wakeup();
}

// The slave's tty writes here: as much as fits, for the master.
static size_t put_output(struct tty *tty, const char *text, size_t len) {
    struct pty *pty = tty->priv;
    size_t count = 0;
    while (count < len && pty->output_len < TTY_BUF_SIZE) {
        size_t tail = (pty->output_head + pty->output_len) % TTY_BUF_SIZE;
        pty->output[tail] = text[count];
        pty->output_len++;
        count++;
    }
    if (count > 0) {
        wake(&pty->master_readers);
    }
    return count;
}

// Move up to size bytes out of the ring.
static size_t take_output(struct pty *pty, char *dest, size_t size) {
    size_t count = 0;
    while (count < size && pty->output_len > 0) {
        dest[count] = pty->output[pty->output_head];
        pty->output_head = (pty->output_head + 1) % TTY_BUF_SIZE;
        pty->output_len--;
        count++;
    }
    return count;
}

// The slave was opened, and everyone has closed it since: the shell on it has
// ended.
static bool has_lost_slave(const struct pty *pty) {
    return pty->had_slave && pty->slave_count == 0;
}

static void release_if_closed(struct pty *pty) {
    if (!pty->is_master_open && pty->slave_count == 0) {
        pty->is_used = false;
    }
}

// --- the master --------------------------------------------------------------

static long master_read(struct file *file, void *user_buf, size_t size) {
    struct pty *pty = file->data;

    // Wait for output
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (pty->output_len == 0) {
        long error = 0;
        if (has_lost_slave(pty)) {
            error = -EIO; // as Linux reports it
        } else if (file->flags & O_NONBLOCK) {
            error = -EAGAIN;
        } else if (waitq_sleep_intr(&pty->master_readers) != 0) {
            error = -ERESTARTSYS;
        }
        if (error) {
            spin_unlock_irqrestore(&sched_lock, flags);
            return error;
        }
    }

    // Take it, and wake the slave's writers: there is room now
    char text[TTY_BUF_SIZE];
    size_t len =
        take_output(pty, text, size < sizeof(text) ? size : sizeof(text));
    wake(&pty->tty.writers);
    spin_unlock_irqrestore(&sched_lock, flags);
    return copy_to_user(user_buf, text, len) == 0 ? (long)len : -EFAULT;
}

// Whether the slave can take one more byte.
static bool has_input_room(const struct pty *pty) {
    const struct tty *tty = &pty->tty;
    if (has_lost_slave(pty)) {
        return true; // no one will read it: take it all, and lose it
    }
    if (!(tty->termios.c_lflag & ICANON)) {
        return tty->input_len < TTY_BUF_SIZE;
    }
    if (tty->ready_count == 0) {
        // no one can read before the line ends, so do not wait for a reader
        return true;
    }
    return tty->ready_count < TTY_READY_MAX &&
           tty->input_len + tty->line_len < TTY_BUF_SIZE;
}

// Give the slave some bytes as if typed, *count of them before an error.
static long type_bytes(struct pty *pty, const char *text, size_t len,
                       bool nonblock, size_t *count) {
    long error = 0;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    *count = 0;
    while (*count < len && !error) {
        if (has_input_room(pty)) {
            tty_input_locked(&pty->tty, text[(*count)++]);
        } else if (nonblock) {
            error = -EAGAIN;
        } else if (waitq_sleep_intr(&pty->tty.writers) != 0) {
            error = -ERESTARTSYS;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return error;
}

static long master_write(struct file *file, const void *user_buf, size_t size) {
    struct pty *pty = file->data;
    size_t done = 0;
    while (done < size) {
        // Copy a chunk in, and type it
        char chunk[256];
        size_t chunk_len =
            size - done < sizeof(chunk) ? size - done : sizeof(chunk);
        size_t count = 0;
        long error = -EFAULT;
        if (copy_from_user(chunk, (const char *)user_buf + done, chunk_len) ==
            0) {
            error = type_bytes(pty, chunk, chunk_len, file->flags & O_NONBLOCK,
                               &count);
        }
        done += count;

        // Stop at an error; say how much was typed, if any was
        if (error) {
            return done > 0 ? (long)done : error;
        }
    }
    return done;
}

static long master_ioctl(struct file *file, unsigned long request, void *arg) {
    struct pty *pty = file->data;
    int value;
    switch (request) {
    case TIOCSPTLCK:
        if (copy_from_user(&value, arg, sizeof(value)) != 0) {
            return -EFAULT;
        }
        pty->is_locked = value != 0;
        return 0;
    case TIOCGPTN:
        value = pty->tty.index;
        break;
    // though it is not our terminal
    case TIOCGPGRP:
        value = pty->tty.foreground_pgid;
        break;
    case FIONREAD:
        value = pty->output_len;
        break;
    default:
        return tty_ioctl(&pty->tty, file, request, arg);
    }
    return copy_to_user(arg, &value, sizeof(value));
}

static void master_close(struct file *file) {
    struct pty *pty = file->data;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    pty->is_master_open = false;
    tty_hang_up_locked(&pty->tty);
    release_if_closed(pty);
    spin_unlock_irqrestore(&sched_lock, flags);
}

static int master_poll(struct file *file) {
    struct pty *pty = file->data;
    int events = has_input_room(pty) ? POLLOUT : 0;
    if (pty->output_len > 0) {
        events |= POLLIN;
    } else if (has_lost_slave(pty)) {
        events |= POLLIN | POLLHUP; // a read says EIO
    }
    return events;
}

static const struct file_ops master_ops = {
    .read = master_read,
    .write = master_write,
    .ioctl = master_ioctl,
    .poll = master_poll,
    .close = master_close,
};

// Take a free pair, or give null.
static struct pty *reserve_pty() {
    struct pty *found = nullptr;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (int i = 0; i < PTY_MAX && !found; i++) {
        if (!ptys[i].is_used) {
            found = &ptys[i];
            found->is_used = true;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return found;
}

int pty_open_master(int flags, struct file **out) {
    // Reserve a pair, and make its file
    struct pty *pty = reserve_pty();
    if (!pty) {
        return -ENOSPC;
    }
    struct file *file = file_create(&master_ops, flags, pty);
    if (!file) {
        pty->is_used = false;
        return -ENOMEM;
    }

    // Set up its terminal and its ring
    tty_init(&pty->tty, put_output);
    pty->tty.priv = pty;
    pty->tty.index = pty - ptys;
    pty->output_head = 0;
    pty->output_len = 0;
    waitq_init(&pty->master_readers);

    // Let a slave be opened: is_master_open last, when all the rest is new
    uint64_t lock_flags = spin_lock_irqsave(&sched_lock);
    pty->slave_count = 0;
    pty->had_slave = false;
    pty->is_locked = true;
    pty->uid = curproc()->cred.ruid;
    pty->gid = TTY_GID;
    pty->mode = 0620;
    pty->is_master_open = true;
    spin_unlock_irqrestore(&sched_lock, lock_flags);
    *out = file;
    return 0;
}

// --- the slave ---------------------------------------------------------------

static struct tty *get_slave_tty(struct file *file) {
    struct pty *pty = file->data;
    return &pty->tty;
}

static long slave_read(struct file *file, void *buf, size_t size) {
    long len =
        tty_read(get_slave_tty(file), buf, size, file->flags & O_NONBLOCK);
    if (len > 0) {
        tty_update_atime(file);
    }
    return len;
}

static long slave_write(struct file *file, const void *buf, size_t size) {
    return tty_write(get_slave_tty(file), buf, size, file->flags & O_NONBLOCK);
}

static long slave_ioctl(struct file *file, unsigned long request, void *arg) {
    return tty_ioctl(get_slave_tty(file), file, request, arg);
}

static void drop_slave(struct pty *pty) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    pty->slave_count--;
    wake(&pty->master_readers); // a read says EIO once none is left,
    wake(&pty->tty.writers);    // and a write waits for no one
    release_if_closed(pty);
    spin_unlock_irqrestore(&sched_lock, flags);
}

static void slave_close(struct file *file) { drop_slave(file->data); }

static int slave_poll(struct file *file) {
    struct pty *pty = file->data;
    int events = tty_poll_locked(&pty->tty);
    bool can_write = !pty->tty.hung_up && !pty->tty.output_stopped;
    if (can_write && pty->output_len < TTY_BUF_SIZE) {
        events |= POLLOUT;
    }
    return events;
}

static const struct file_ops slave_ops = {
    .read = slave_read,
    .write = slave_write,
    .ioctl = slave_ioctl,
    .poll = slave_poll,
    .close = slave_close,
};

// Count one more slave, if it may be opened now.
static int add_slave(struct pty *pty) {
    int error = 0;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    if (!pty->is_used) {
        error = -ENOENT;
    } else if (pty->is_locked || !pty->is_master_open) {
        error = -EIO;
    } else {
        pty->slave_count++;
        pty->had_slave = true;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return error;
}

int pty_open_slave(int index, int flags, struct file **out) {
    if (index < 0 || index >= PTY_MAX) {
        return -ENOENT;
    }
    struct pty *pty = &ptys[index];
    int error = add_slave(pty);
    if (error) {
        return error;
    }
    *out = file_create(&slave_ops, flags, pty);
    if (!*out) {
        drop_slave(pty);
        return -ENOMEM;
    }
    tty_finish_open(&pty->tty, flags);
    return 0;
}

// --- for devfs ---------------------------------------------------------------

bool pty_exists(int index) {
    return index >= 0 && index < PTY_MAX && ptys[index].is_used &&
           ptys[index].is_master_open;
}

void pty_get_attr(int index, uint32_t *mode, uint32_t *uid, uint32_t *gid) {
    *mode = ptys[index].mode;
    *uid = ptys[index].uid;
    *gid = ptys[index].gid;
}

void pty_set_attr(int index, uint32_t mode, uint32_t uid, uint32_t gid) {
    ptys[index].mode = mode;
    ptys[index].uid = uid;
    ptys[index].gid = gid;
}

void tty_update_atime(struct file *file) {
    if (file->vnode) {
        file->vnode->atime = time_get_real() / NSEC;
    }
}
