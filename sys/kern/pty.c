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

struct pty {
    struct tty tty;
    char out[TTY_BUF];
    size_t out_head, out_len;
    struct waitq master_readers;
    bool used, master_open;
    int slaves;
    bool slave_seen, locked;
    uint32_t uid, gid, mode;
};

static struct pty ptys[PTY_MAX];

static void wake(struct waitq *wq) {
    waitq_wakeup_all(wq);
    poll_wakeup();
}

static size_t to_master(struct tty *t, const char *p, size_t n) {
    struct pty *pty = t->priv;
    size_t k = 0;
    for (; k < n && pty->out_len < TTY_BUF; k++) {
        pty->out[(pty->out_head + pty->out_len++) % TTY_BUF] = p[k];
    }
    if (k) {
        wake(&pty->master_readers);
    }
    return k;
}

static void release_if_done(struct pty *pty) {
    if (!pty->master_open && !pty->slaves) {
        pty->used = false;
    }
}

/*
 * Master
 */

static long master_read(struct file *f, void *ubuf, size_t n) {
    struct pty *pty = f->data;
    char buf[TTY_BUF];
    if (n > sizeof(buf)) {
        n = sizeof(buf);
    }

    // Wait for output
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (!pty->out_len) {
        long err = 0;
        if (pty->slave_seen && !pty->slaves) {
            err = -EIO;
        } else if (f->flags & O_NONBLOCK) {
            err = -EAGAIN;
        } else if (waitq_sleep_intr(&pty->master_readers) != 0) {
            err = -ERESTARTSYS;
        }
        if (err) {
            spin_unlock_irqrestore(&sched_lock, flags);
            return err;
        }
    }

    // Take output
    size_t got = 0;
    for (; got < n && pty->out_len; got++) {
        buf[got] = pty->out[pty->out_head];
        pty->out_head = (pty->out_head + 1) % TTY_BUF;
        pty->out_len--;
    }

    // Wake and copy to user
    wake(&pty->tty.writers);
    spin_unlock_irqrestore(&sched_lock, flags);
    return copy_to_user(ubuf, buf, got) ? -EFAULT : (long)got;
}

static bool input_room(const struct pty *pty) {
    const struct tty *t = &pty->tty;
    if (pty->slave_seen && !pty->slaves) {
        return 1;
    }
    if (t->t.c_lflag & ICANON) {
        return !t->eol_count ||
               (t->eol_count < TTY_EOLS && t->in_len + t->line_len < TTY_BUF);
    }
    return t->in_len < TTY_BUF;
}

static long master_write(struct file *f, const void *ubuf, size_t n) {
    struct pty *pty = f->data;
    char chunk[256];
    for (size_t done = 0; done < n;) {
        size_t k = n - done < sizeof(chunk) ? n - done : sizeof(chunk);
        if (copy_from_user(chunk, (const char *)ubuf + done, k) != 0) {
            return done ? (long)done : -EFAULT;
        }
        long err = 0;
        size_t i = 0;
        uint64_t flags = spin_lock_irqsave(&sched_lock);
        while (i < k && !err) {
            if (input_room(pty)) {
                tty_input_locked(&pty->tty, chunk[i++]);
            } else if (f->flags & O_NONBLOCK) {
                err = -EAGAIN;
            } else if (waitq_sleep_intr(&pty->tty.writers) != 0) {
                err = -ERESTARTSYS;
            }
        }
        spin_unlock_irqrestore(&sched_lock, flags);
        done += i;
        if (err) {
            return done ? (long)done : err;
        }
    }
    return n;
}

static long master_ioctl(struct file *f, unsigned long req, void *arg) {
    struct pty *pty = f->data;
    int v;
    switch (req) {
    case TIOCGPTN:
        v = pty->tty.index;
        return copy_to_user(arg, &v, sizeof(v));
    case TIOCSPTLCK:
        if (copy_from_user(&v, arg, sizeof(v)) != 0) {
            return -EFAULT;
        }
        pty->locked = v != 0;
        return 0;
    case TIOCGPGRP:
        v = pty->tty.pgrp;
        return copy_to_user(arg, &v, sizeof(v));
    case FIONREAD:
        v = pty->out_len;
        return copy_to_user(arg, &v, sizeof(v));
    default:
        return tty_ioctl(&pty->tty, f, req, arg);
    }
}

static void master_close(struct file *f) {
    struct pty *pty = f->data;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    pty->master_open = false;
    tty_hangup_locked(&pty->tty);
    release_if_done(pty);
    spin_unlock_irqrestore(&sched_lock, flags);
}

static int master_poll(struct file *f) {
    struct pty *pty = f->data;
    int r = input_room(pty) ? POLLOUT : 0;
    if (pty->out_len) {
        r |= POLLIN;
    } else if (pty->slave_seen && !pty->slaves) {
        r |= POLLIN | POLLHUP;
    }
    return r;
}

static const struct file_ops master_ops = {
    .read = master_read,
    .write = master_write,
    .ioctl = master_ioctl,
    .poll = master_poll,
    .close = master_close,
};

int pty_open_master(int flags, struct file **out) {
    // Reserve a free pair
    uint64_t lf = spin_lock_irqsave(&sched_lock);
    struct pty *pty = nullptr;
    for (int i = 0; i < PTY_MAX; i++) {
        if (!ptys[i].used) {
            pty = &ptys[i];
            break;
        }
    }
    if (!pty) {
        spin_unlock_irqrestore(&sched_lock, lf);
        return -ENOSPC;
    }
    pty->used = true;
    spin_unlock_irqrestore(&sched_lock, lf);

    // Make file and terminal
    struct file *f = file_create(&master_ops, flags, pty);
    if (!f) {
        pty->used = false;
        return -ENOMEM;
    }
    int index = pty - ptys;
    tty_init(&pty->tty, to_master);
    pty->tty.priv = pty;
    pty->tty.index = index;
    pty->out_head = pty->out_len = 0;
    waitq_init(&pty->master_readers);

    // Make it ready for slaves
    lf = spin_lock_irqsave(&sched_lock);
    pty->slaves = 0;
    pty->slave_seen = false;
    pty->locked = true;
    pty->uid = curproc()->cred.ruid;
    pty->gid = 5; // tty group
    pty->mode = 0620;
    pty->master_open = true;
    spin_unlock_irqrestore(&sched_lock, lf);
    *out = f;
    return 0;
}

/*
 * Slave
 */

static long slave_read(struct file *f, void *buf, size_t n) {
    long r =
        tty_read(&((struct pty *)f->data)->tty, buf, n, f->flags & O_NONBLOCK);
    if (r > 0) {
        tty_used(f);
    }
    return r;
}

static long slave_write(struct file *f, const void *buf, size_t n) {
    return tty_write(&((struct pty *)f->data)->tty, buf, n,
                     f->flags & O_NONBLOCK);
}

static long slave_ioctl(struct file *f, unsigned long req, void *arg) {
    return tty_ioctl(&((struct pty *)f->data)->tty, f, req, arg);
}

static void slave_close(struct file *f) {
    struct pty *pty = f->data;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    pty->slaves--;
    wake(&pty->master_readers);
    wake(&pty->tty.writers);
    release_if_done(pty);
    spin_unlock_irqrestore(&sched_lock, flags);
}

static int slave_poll(struct file *f) {
    struct pty *pty = f->data;
    int r = tty_poll_locked(&pty->tty);
    if (!pty->tty.hungup && !pty->tty.out_stopped && pty->out_len < TTY_BUF) {
        r |= POLLOUT;
    }
    return r;
}

static const struct file_ops slave_ops = {
    .read = slave_read,
    .write = slave_write,
    .ioctl = slave_ioctl,
    .poll = slave_poll,
    .close = slave_close,
};

int pty_open_slave(int index, int flags, struct file **out) {
    if (index < 0 || index >= PTY_MAX) {
        return -ENOENT;
    }

    // Check it is used, unlocked, and the master open
    struct pty *pt = &ptys[index];
    uint64_t lf = spin_lock_irqsave(&sched_lock);
    int err = !pt->used ? -ENOENT : pt->locked || !pt->master_open ? -EIO : 0;
    if (!err) {
        pt->slaves++;
        pt->slave_seen = 1;
    }
    spin_unlock_irqrestore(&sched_lock, lf);
    if (err) {
        return err;
    }

    // Make its file
    if (!(*out = file_create(&slave_ops, flags, pt))) {
        lf = spin_lock_irqsave(&sched_lock);
        pt->slaves--;
        release_if_done(pt);
        spin_unlock_irqrestore(&sched_lock, lf);
        return -ENOMEM;
    }

    // Open the terminal
    tty_opened(&pt->tty, flags);
    return 0;
}

bool pty_exists(int index) {
    return index >= 0 && index < PTY_MAX && ptys[index].used &&
           ptys[index].master_open;
}

void pty_attr(int index, uint32_t *mode, uint32_t *uid, uint32_t *gid) {
    *mode = ptys[index].mode, *uid = ptys[index].uid, *gid = ptys[index].gid;
}

void pty_set_attr(int index, uint32_t mode, uint32_t uid, uint32_t gid) {
    ptys[index].mode = mode, ptys[index].uid = uid, ptys[index].gid = gid;
}

struct tty *pty_tty(int index) { return &ptys[index].tty; }

void tty_used(struct file *f) {
    if (f->vnode) {
        f->vnode->atime = time_get_real() / NSEC;
    }
}
