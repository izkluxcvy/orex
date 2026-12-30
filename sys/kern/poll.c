#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memset.h>
#include <resource.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

// Every poll and select waits here, and looks again at each wakeup.
static struct waitq poll_wq;

void poll_wakeup() { waitq_wakeup_all(&poll_wq); }

#define POLLRDNORM 0x040
#define POLLRDBAND 0x080
#define POLLWRNORM 0x100
#define POLLWRBAND 0x200

#define UNASKED_EVENTS (POLLERR | POLLHUP | POLLNVAL) // reported even so

struct pollfd {
    int32_t fd;
    int16_t events, revents;
};

// Room for count items, or for one: kmalloc takes no 0.
static void *alloc_array(size_t count, size_t item_size) {
    return kmalloc((count ? count : 1) * item_size);
}

// What of the wanted events the file has now; null is a descriptor that is not
// open.
static int get_events(struct file *file, int wanted) {
    if (!file) {
        return POLLNVAL;
    }
    int events = POLLIN | POLLOUT; // of a file that never makes one wait
    if (file->ops->poll) {
        events = file->ops->poll(file);
    }
    if (events & POLLIN) {
        events |= POLLRDNORM;
    }
    if (events & POLLOUT) {
        events |= POLLWRNORM;
    }
    return events & (wanted | UNASKED_EVENTS);
}

// Fills each revents in, and returns how many are not 0.
static int check_files(struct pollfd *fds, size_t count) {
    int ready_count = 0;
    for (size_t i = 0; i < count; i++) {
        fds[i].revents = 0;
        if (fds[i].fd >= 0) {
            fds[i].revents = get_events(fd_peek(fds[i].fd), fds[i].events);
        }
        ready_count += fds[i].revents != 0;
    }
    return ready_count;
}

// Returns how many are ready, 0 at the deadline; a deadline of 0 never comes.
static long wait_for_files(struct pollfd *fds, size_t count,
                           uint64_t deadline) {
    // Look, and sleep until a change; then look again
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    long result = check_files(fds, count);
    int error = 0;
    while (result == 0 && error == 0) {
        error = deadline ? sleep_until(&poll_wq, deadline)
                         : waitq_sleep_intr(&poll_wq);
        result = check_files(fds, count);
    }

    // A signal, and nothing ready
    if (result == 0 && error == -EINTR) {
        result = -ERESTARTNOHAND; // EINTR once a handler runs
        // else it runs again, to the same time
        curthread->sleep_deadline = deadline;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return result;
}

// The time ns from now; for a call run again after a stop, the time it first
// had.
static uint64_t get_deadline(int64_t ns) {
    uint64_t first_deadline = curthread->sleep_deadline;
    curthread->sleep_deadline = 0;
    if (first_deadline) {
        return first_deadline;
    }
    return time_get_mono() + (uint64_t)ns + 1; // never 0
}

// Without a timeout the deadline is 0, for none.
static long copy_timeout_in(const struct k_timespec *user_timeout,
                            uint64_t *deadline) {
    *deadline = 0;
    if (!user_timeout) {
        return 0;
    }
    int64_t ns;
    long err = copy_timespec_in(user_timeout, &ns);
    if (err) {
        return err;
    }
    *deadline = get_deadline(ns);
    return 0;
}

static long copy_mask_in(const uint64_t *user_mask, long set_size,
                         uint64_t *mask) {
    if (set_size != sizeof(*mask)) {
        return -EINVAL;
    }
    return copy_from_user(mask, user_mask, sizeof(*mask));
}

// poll, once its deadline is known.
static long poll_until(void *user_fds, long fd_count, uint64_t deadline) {
    if (fd_count < 0 || (uint64_t)fd_count > rlimit_get(RLIMIT_NOFILE)) {
        return -EINVAL;
    }
    size_t size = fd_count * sizeof(struct pollfd);
    struct pollfd *fds = alloc_array(fd_count, sizeof(struct pollfd));
    if (!fds) {
        return -ENOMEM;
    }
    long result = copy_from_user(fds, user_fds, size);
    if (result == 0) {
        result = wait_for_files(fds, fd_count, deadline);
    }
    if (result >= 0 && copy_to_user(user_fds, fds, size) != 0) {
        result = -EFAULT;
    }
    kfree(fds);
    return result;
}

long sys_poll(void *user_fds, long fd_count, long timeout_ms) {
    int ms = timeout_ms; // the user's int
    uint64_t deadline = ms < 0 ? 0 : get_deadline(ms * 1000000L);
    return poll_until(user_fds, fd_count, deadline);
}

long sys_ppoll(void *user_fds, long fd_count,
               const struct k_timespec *user_timeout, const uint64_t *user_mask,
               long set_size) {
    uint64_t mask, deadline;
    long err = copy_timeout_in(user_timeout, &deadline);
    if (!err && user_mask) {
        err = copy_mask_in(user_mask, set_size, &mask);
    }
    if (err) {
        return err;
    }
    if (user_mask) {
        signal_set_wait_mask(mask);
    }
    long result = poll_until(user_fds, fd_count, deadline);
    if (user_mask) {
        signal_restore_mask(result);
    }
    return result;
}

// --- select, as poll ---------------------------------------------------------

#define MAX_SELECT_FDS 1024 // FD_SETSIZE's
#define WORD_BITS      64

enum { READ_SET, WRITE_SET, EXCEPT_SET, SET_COUNT };

// A bit for each descriptor, in each of the three sets.
struct fd_sets {
    uint64_t words[SET_COUNT][MAX_SELECT_FDS / WORD_BITS];
};

// What to ask poll for a descriptor in a set, and which answers keep it there.
static const struct {
    int wanted, answers;
} set_events[SET_COUNT] = {
    [READ_SET] = {POLLIN, POLLIN | POLLHUP | POLLERR},
    [WRITE_SET] = {POLLOUT, POLLOUT | POLLERR},
    [EXCEPT_SET] = {POLLPRI, POLLPRI},
};

static size_t get_set_size(int fd_limit) {
    return (fd_limit + WORD_BITS - 1) / WORD_BITS * sizeof(uint64_t);
}

static bool is_in_set(const struct fd_sets *sets, int set, int fd) {
    return sets->words[set][fd / WORD_BITS] >> (fd % WORD_BITS) & 1;
}

static void add_to_set(struct fd_sets *sets, int set, int fd) {
    sets->words[set][fd / WORD_BITS] |= 1ULL << (fd % WORD_BITS);
}

// Makes a pollfd for each descriptor that is in a set, and returns how many.
static size_t make_pollfds(const struct fd_sets *sets, int fd_limit,
                           struct pollfd *fds) {
    size_t count = 0;
    for (int fd = 0; fd < fd_limit; fd++) {
        int wanted = 0;
        for (int set = 0; set < SET_COUNT; set++) {
            if (is_in_set(sets, set, fd)) {
                wanted |= set_events[set].wanted;
            }
        }
        if (wanted) {
            fds[count++] = (struct pollfd){.fd = fd, .events = wanted};
        }
    }
    return count;
}

// Puts what is ready in the sets, and returns how many bits that is.
static long fill_sets(const struct pollfd *fds, size_t count,
                      struct fd_sets *sets) {
    long bit_count = 0;
    for (size_t i = 0; i < count; i++) {
        if (fds[i].revents & POLLNVAL) {
            return -EBADF;
        }
        for (int set = 0; set < SET_COUNT; set++) {
            bool was_asked = fds[i].events & set_events[set].wanted;
            if (was_asked && (fds[i].revents & set_events[set].answers)) {
                add_to_set(sets, set, fds[i].fd);
                bit_count++;
            }
        }
    }
    return bit_count;
}

// select, once its deadline is known. fd_limit is one more than the highest
// descriptor.
static long select_until(long fd_limit, uint64_t *const user_sets[SET_COUNT],
                         uint64_t deadline) {
    // Copy in the three sets
    if (fd_limit < 0 || fd_limit > MAX_SELECT_FDS) {
        return -EINVAL;
    }
    struct fd_sets sets = {};
    size_t set_size = get_set_size(fd_limit);
    for (int set = 0; set < SET_COUNT; set++) {
        if (user_sets[set] &&
            copy_from_user(sets.words[set], user_sets[set], set_size) != 0) {
            return -EFAULT;
        }
    }

    // Turn them into pollfds; poll; turn the answers back into sets
    struct pollfd *fds = alloc_array(fd_limit, sizeof(struct pollfd));
    if (!fds) {
        return -ENOMEM;
    }
    size_t count = make_pollfds(&sets, fd_limit, fds);
    long result = wait_for_files(fds, count, deadline);
    memset(&sets, 0, sizeof(sets));
    if (result > 0) {
        result = fill_sets(fds, count, &sets);
    }
    kfree(fds);
    if (result < 0) {
        return result;
    }

    // Copy them out
    for (int set = 0; set < SET_COUNT; set++) {
        if (user_sets[set] &&
            copy_to_user(user_sets[set], sets.words[set], set_size) != 0) {
            return -EFAULT;
        }
    }
    return result;
}

struct k_timeval {
    int64_t sec, usec;
};

long sys_select(long fd_limit, void *user_read, void *user_write,
                void *user_except, void *user_timeout) {
    uint64_t deadline = 0;
    if (user_timeout) {
        struct k_timeval timeout;
        if (copy_from_user(&timeout, user_timeout, sizeof(timeout)) != 0) {
            return -EFAULT;
        }
        if (timeout.sec < 0 || timeout.usec < 0 || timeout.usec >= 1000000) {
            return -EINVAL;
        }
        struct k_timespec ts = {.sec = timeout.sec,
                                .nsec = timeout.usec * 1000};
        deadline = get_deadline(timespec_to_ns(ts));
    }
    uint64_t *user_sets[SET_COUNT] = {user_read, user_write, user_except};
    return select_until(fd_limit, user_sets, deadline);
}

long sys_pselect6(long fd_limit, void *user_read, void *user_write,
                  void *user_except, const struct k_timespec *user_timeout,
                  const void *user_mask) {
    // Read the timeout and the mask, which comes with its size
    uint64_t mask, deadline;
    struct {
        const uint64_t *user_set;
        long set_size;
    } mask_arg = {};
    long err = copy_timeout_in(user_timeout, &deadline);
    if (!err && user_mask) {
        err = copy_from_user(&mask_arg, user_mask, sizeof(mask_arg));
    }
    if (!err && mask_arg.user_set) {
        err = copy_mask_in(mask_arg.user_set, mask_arg.set_size, &mask);
    }
    if (err) {
        return err;
    }

    // Wait under the mask
    uint64_t *user_sets[SET_COUNT] = {user_read, user_write, user_except};
    if (mask_arg.user_set) {
        signal_set_wait_mask(mask);
    }
    long result = select_until(fd_limit, user_sets, deadline);
    if (mask_arg.user_set) {
        signal_restore_mask(result);
    }
    return result;
}
