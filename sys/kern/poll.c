#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memset.h>
#include <proc.h>
#include <resource.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

static struct waitq poll_wq;

void poll_wakeup() { waitq_wakeup_all(&poll_wq); }

#define POLLRDNORM 0x040
#define POLLRDBAND 0x080
#define POLLWRNORM 0x100
#define POLLWRBAND 0x200
#define ALWAYS     (POLLERR | POLLHUP | POLLNVAL)

struct pollfd {
    int32_t fd;
    int16_t events, revents;
};

static int scan(struct pollfd *fds, size_t n) {
    int ready = 0;
    for (size_t i = 0; i < n; i++) {
        fds[i].revents = 0;
        if (fds[i].fd < 0) {
            continue;
        }
        struct file *f = fd_peek(fds[i].fd);
        int r = POLLNVAL;
        if (f) {
            r = f->ops->poll ? f->ops->poll(f) : POLLIN | POLLOUT;
            r |= (r & POLLIN ? POLLRDNORM : 0) | (r & POLLOUT ? POLLWRNORM : 0);
        }
        fds[i].revents = (int16_t)(r & (fds[i].events | ALWAYS));
        ready += fds[i].revents != 0;
    }
    return ready;
}

static long do_poll(struct pollfd *fds, size_t n, uint64_t deadline) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    long ret;
    while (1) {
        if ((ret = scan(fds, n)) != 0) {
            break;
        }
        int r = deadline ? sleep_until(&poll_wq, deadline)
                         : waitq_sleep_intr(&poll_wq);
        if (r == -ETIMEDOUT) {
            ret = scan(fds, n);
            break;
        }
        if (r == -EINTR) {
            ret = -ERESTARTNOHAND;
            break;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return ret;
}

static uint64_t after_ns(uint64_t ns) {
    uint64_t d = time_get_mono() + ns;
    return d ? d : 1;
}

static long check_ts(const struct k_timespec *ts) {
    return ts->sec < 0 || ts->nsec < 0 || ts->nsec >= NSEC ? -EINVAL : 0;
}

static uint64_t ts_deadline(const struct k_timespec *ts) {
    return after_ns((uint64_t)ts->sec * NSEC + (uint64_t)ts->nsec);
}

static long poll_fds(void *ufds, long nfds, uint64_t deadline) {
    if (nfds < 0 || (uint64_t)nfds > rlimit_cur(RLIMIT_NOFILE)) {
        return -EINVAL;
    }
    size_t size = (size_t)nfds * sizeof(struct pollfd);
    struct pollfd *fds = kmalloc(size ? size : 1);
    if (!fds) {
        return -ENOMEM;
    }
    long ret = copy_from_user(fds, ufds, size);
    if (!ret) {
        ret = do_poll(fds, (size_t)nfds, deadline);
    }
    if (ret >= 0 && copy_to_user(ufds, fds, size) != 0) {
        ret = -EFAULT;
    }
    kfree(fds);
    return ret;
}

long sys_poll(void *ufds, long nfds, long timeout_ms) {
    uint64_t deadline =
        timeout_ms < 0 ? 0 : after_ns((uint64_t)timeout_ms * 1000000);
    return poll_fds(ufds, nfds, deadline);
}

static long mask_in(const uint64_t *umask, long setsize, uint64_t *mask) {
    if (setsize != sizeof(uint64_t)) {
        return -EINVAL;
    }
    return copy_from_user(mask, umask, sizeof(*mask));
}

long sys_ppoll(void *ufds, long nfds, const struct k_timespec *uts,
               const uint64_t *umask, long setsize) {
    struct k_timespec ts;
    uint64_t mask, deadline = 0;
    long err;
    if (uts) {
        if ((err = copy_from_user(&ts, uts, sizeof(ts))) != 0 ||
            (err = check_ts(&ts)) != 0) {
            return err;
        }
        deadline = ts_deadline(&ts);
    }
    if (umask && (err = mask_in(umask, setsize, &mask)) != 0) {
        return err;
    }
    if (umask) {
        signal_mask_during(mask);
    }
    long ret = poll_fds(ufds, nfds, deadline);
    if (umask) {
        signal_mask_end(ret);
    }
    return ret;
}

/*
 * select
 */

#define FD_WORDS ((PROC_FD_MAX + 63) / 64)

static long do_select(long nfds, uint64_t *usets[3], uint64_t deadline) {
    if (nfds < 0 || nfds > 1024) {
        return -EINVAL;
    }
    if (nfds > PROC_FD_MAX) {
        nfds = PROC_FD_MAX;
    }
    size_t words = ((size_t)nfds + 63) / 64;
    uint64_t in[3][FD_WORDS] = {0};
    uint64_t out[3][FD_WORDS] = {0};
    for (int k = 0; k < 3; k++) {
        if (usets[k] && copy_from_user(in[k], usets[k], words * 8) != 0) {
            return -EFAULT;
        }
        if (nfds % 64) {
            in[k][words - 1] &= (1ULL << (nfds % 64)) - 1;
        }
    }

    struct pollfd *fds = kmalloc(sizeof(*fds) * (size_t)(nfds ? nfds : 1));
    if (!fds) {
        return -ENOMEM;
    }
    size_t n = 0;
    for (long fd = 0; fd < nfds; fd++) {
        uint64_t bit = 1ULL << (fd % 64);
        int ev = (in[0][fd / 64] & bit ? POLLIN : 0) |
                 (in[1][fd / 64] & bit ? POLLOUT : 0) |
                 (in[2][fd / 64] & bit ? POLLPRI : 0);
        if (ev) {
            fds[n++] =
                (struct pollfd){.fd = (int32_t)fd, .events = (int16_t)ev};
        }
    }

    long ret = do_poll(fds, n, deadline);
    for (size_t i = 0; ret > 0 && i < n; i++) {
        if (fds[i].revents & POLLNVAL) {
            ret = -EBADF;
        }
    }
    if (ret > 0) {
        ret = 0;
        for (size_t i = 0; i < n; i++) {
            int fd = fds[i].fd;
            int rev = fds[i].revents;
            int ev = fds[i].events;
            uint64_t bit = 1ULL << (fd % 64);
            int set[3] = {(ev & POLLIN) && (rev & (POLLIN | POLLHUP | POLLERR)),
                          (ev & POLLOUT) && (rev & (POLLOUT | POLLERR)),
                          (ev & POLLPRI) && (rev & POLLPRI)};
            for (int k = 0; k < 3; k++) {
                if (set[k]) {
                    out[k][fd / 64] |= bit;
                    ret++;
                }
            }
        }
    }
    kfree(fds);
    for (int k = 0; ret >= 0 && k < 3; k++) {
        if (usets[k] && copy_to_user(usets[k], out[k], words * 8) != 0) {
            ret = -EFAULT;
        }
    }
    return ret;
}

struct k_timeval {
    int64_t sec, usec;
};

long sys_select(long nfds, void *urd, void *uwr, void *uex, void *utv) {
    uint64_t deadline = 0;
    if (utv) {
        struct k_timeval tv;
        if (copy_from_user(&tv, utv, sizeof(tv)) != 0) {
            return -EFAULT;
        }
        if (tv.sec < 0 || tv.usec < 0 || tv.usec >= 1000000) {
            return -EINVAL;
        }
        deadline = after_ns((uint64_t)tv.sec * NSEC + (uint64_t)tv.usec * 1000);
    }
    uint64_t *sets[3] = {urd, uwr, uex};
    return do_select(nfds, sets, deadline);
}

long sys_pselect6(long nfds, void *urd, void *uwr, void *uex,
                  const struct k_timespec *uts, const void *usig) {
    uint64_t deadline = 0, mask = 0;
    struct k_timespec ts;
    long err;
    if (uts) {
        if ((err = copy_from_user(&ts, uts, sizeof(ts))) != 0 ||
            (err = check_ts(&ts)) != 0) {
            return err;
        }
        deadline = ts_deadline(&ts);
    }
    struct {
        const uint64_t *set;
        long size;
    } sig = {0};
    if (usig && copy_from_user(&sig, usig, sizeof(sig)) != 0) {
        return -EFAULT;
    }
    if (sig.set && (err = mask_in(sig.set, sig.size, &mask)) != 0) {
        return err;
    }
    if (sig.set) {
        signal_mask_during(mask);
    }
    uint64_t *sets[3] = {urd, uwr, uex};
    long ret = do_select(nfds, sets, deadline);
    if (sig.set) {
        signal_mask_end(ret);
    }
    return ret;
}
