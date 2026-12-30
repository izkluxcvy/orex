#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <futex.h>
#include <ktime.h>
#include <proc.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>
#include <vm.h>
#include <waitq.h>

// A futex is its address space and address, or for one in shared memory
// without FUTEX_PRIVATE_FLAG, the object and offset every mapping agrees
// on. Each waiter sleeps on its own queue, so signals and timeouts reach it
// as in any other sleep.

struct futex_key {
    void *space;     // a vmspace, or a vobj
    uint64_t offset; // the address, or the offset in the object
};

struct waiter {
    struct futex_key key;
    uint32_t bitset;
    bool is_woken;
    struct waitq wait_queue;
    struct waiter *next;
};

static struct futex_key get_key(uint32_t *user_word, bool is_private) {
    struct futex_key key;
    vm_get_futex_key(curproc()->vm, (uintptr_t)user_word, is_private,
                     &key.space, &key.offset);
    return key;
}

static bool is_waiting_on(const struct waiter *waiter, struct futex_key key) {
    return waiter->key.space == key.space && waiter->key.offset == key.offset;
}

static void append_waiter(struct waiter **list, struct waiter *waiter) {
    while (*list) {
        list = &(*list)->next;
    }
    waiter->next = nullptr;
    *list = waiter;
}

// Checks the word, and has its page mapped, so that it can be read with a lock
// held.
static long fault_in_word(uint32_t *user_word) {
    if ((uintptr_t)user_word % sizeof(*user_word)) {
        return -EINVAL;
    }
    return uaccess_fault_in(user_word, sizeof(*user_word), false) ? -EFAULT : 0;
}

// With a spinlock held the word is only read if already mapped, as a fault then
// could not be taken; false says to fault it in and come back.
static bool try_read_word(uint32_t *user_word, uint32_t *value) {
    return __uaccess_copy(value, user_word, sizeof(*value)) == 0;
}

// Why a waiter nobody woke is up again.
static long get_wait_error(int sleep_result, bool has_deadline) {
    if (sleep_result == -ETIMEDOUT) {
        return -ETIMEDOUT;
    }
    return has_deadline ? -EINTR : -ERESTARTSYS; // a signal
}

static struct waiter *waiters; // under sched_lock, the longest waiting first

static int wake_locked(struct futex_key key, int max_count, uint32_t bitset) {
    int woken_count = 0;
    for (struct waiter **link = &waiters; *link && woken_count < max_count;) {
        struct waiter *waiter = *link;
        if (is_waiting_on(waiter, key) && (waiter->bitset & bitset)) {
            *link = waiter->next;
            waiter->is_woken = true;
            waitq_wakeup_all(&waiter->wait_queue);
            woken_count++;
        } else {
            link = &waiter->next;
        }
    }
    return woken_count;
}

static int wake_waiters(struct futex_key key, int max_count, uint32_t bitset) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    int woken_count = wake_locked(key, max_count, bitset);
    spin_unlock_irqrestore(&sched_lock, flags);
    return woken_count;
}

static void unlink_waiter(struct waiter *waiter) {
    struct waiter **link = &waiters;
    while (*link != waiter) {
        link = &(*link)->next;
    }
    *link = waiter->next;
}

static long wait_on_word(uint32_t *user_word, uint32_t expected,
                         uint64_t deadline, uint32_t bitset, bool is_private) {
    struct waiter waiter = {.key = get_key(user_word, is_private),
                            .bitset = bitset};
    waitq_init(&waiter.wait_queue);

    // Read the word, with the lock held
    uint64_t flags;
    uint32_t value;
    while (1) {
        long err = fault_in_word(user_word);
        if (err) {
            return err;
        }
        flags = spin_lock_irqsave(&sched_lock);
        if (try_read_word(user_word, &value)) {
            break;
        }
        spin_unlock_irqrestore(&sched_lock, flags);
    }

    // Changed already: no sleep
    if (value != expected) {
        spin_unlock_irqrestore(&sched_lock, flags);
        return -EAGAIN;
    }

    // Sleep until woken, or until the time or a signal comes
    append_waiter(&waiters, &waiter);
    int result = deadline ? sleep_until(&waiter.wait_queue, deadline)
                          : waitq_sleep_intr(&waiter.wait_queue);
    long err = 0;
    if (!waiter.is_woken) {
        unlink_waiter(&waiter);
        err = get_wait_error(result, deadline != 0);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return err;
}

// Wakes up to max_wake waiting on the first word, moves up to max_move of the
// rest to the second; how many in all. With expected, only if the first word
// has that value.
static long requeue(uint32_t *user_word, uint32_t *user_word2, int max_wake,
                    long max_move, const uint32_t *expected, bool is_private) {
    if (max_move < 0 || (uintptr_t)user_word2 % sizeof(*user_word2)) {
        return -EINVAL;
    }
    struct futex_key key = get_key(user_word, is_private),
                     key2 = get_key(user_word2, is_private);

    // Read the word, with the lock held
    uint64_t flags;
    uint32_t value;
    while (1) {
        long err = fault_in_word(user_word);
        if (err) {
            return err;
        }
        flags = spin_lock_irqsave(&sched_lock);
        if (!expected || try_read_word(user_word, &value)) {
            break;
        }
        spin_unlock_irqrestore(&sched_lock, flags);
    }
    if (expected && value != *expected) {
        spin_unlock_irqrestore(&sched_lock, flags);
        return -EAGAIN;
    }

    // Wake some; give others the second word
    long count = wake_locked(key, max_wake, FUTEX_BITSET_MATCH_ANY);
    for (struct waiter *waiter = waiters; waiter && max_move;
         waiter = waiter->next) {
        if (is_waiting_on(waiter, key)) {
            waiter->key = key2;
            max_move--;
            count++;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return count;
}

int futex_wake(struct vmspace *vm, uintptr_t addr, int max_count) {
    return wake_waiters((struct futex_key){vm, addr}, max_count,
                        FUTEX_BITSET_MATCH_ANY);
}

// On the monotonic clock; 0 for none.
static long read_deadline(const void *user_timeout, bool is_absolute,
                          bool is_realtime, uint64_t *deadline) {
    *deadline = 0;
    if (!user_timeout) {
        return 0;
    }
    int64_t time_left;
    int err = copy_timespec_in(user_timeout, &time_left);
    if (err) {
        return err;
    }
    if (is_absolute) {
        time_left -= is_realtime ? time_get_real() : (int64_t)time_get_mono();
    }
    if (time_left <= 0) {
        *deadline = 1; // already passed: one look, then ETIMEDOUT
        return 0;
    }
    *deadline = time_get_mono() + (uint64_t)time_left;
    return 0;
}

long sys_futex(uint32_t *user_word, long op, uint32_t value,
               const void *user_timeout, uint32_t *user_word2,
               uint32_t value3) {
    // Take the operation apart
    int command = op & ~(FUTEX_PRIVATE_FLAG | FUTEX_CLOCK_REALTIME);
    bool is_realtime = (op & FUTEX_CLOCK_REALTIME) != 0;
    bool is_private = (op & FUTEX_PRIVATE_FLAG) != 0;
    if (is_realtime && command != FUTEX_WAIT_BITSET) {
        return -ENOSYS; // as Linux, only there
    }

    // The last argument is a bitset for some, which may not be empty
    uint32_t bitset = FUTEX_BITSET_MATCH_ANY;
    if (command == FUTEX_WAIT_BITSET || command == FUTEX_WAKE_BITSET) {
        bitset = value3;
        if (!bitset) {
            return -EINVAL;
        }
    }

    // Do it
    int max_wake = value > INT32_MAX ? INT32_MAX : value;
    switch (command) {
    case FUTEX_WAIT:
    case FUTEX_WAIT_BITSET: {
        uint64_t deadline;
        bool is_absolute = command == FUTEX_WAIT_BITSET;
        long err =
            read_deadline(user_timeout, is_absolute, is_realtime, &deadline);
        return err ? err
                   : wait_on_word(user_word, value, deadline, bitset,
                                  is_private);
    }
    case FUTEX_WAKE:
    case FUTEX_WAKE_BITSET:
        return wake_waiters(get_key(user_word, is_private), max_wake, bitset);
    case FUTEX_REQUEUE:
    case FUTEX_CMP_REQUEUE: {
        long max_move = (uintptr_t)user_timeout; // a count here
        const uint32_t *expected =
            command == FUTEX_CMP_REQUEUE ? &value3 : nullptr;
        return requeue(user_word, user_word2, max_wake, max_move, expected,
                       is_private);
    }
    default:
        return -ENOSYS; // no priority inheritance, no WAKE_OP
    }
}

// --- robust lists ------------------------------------------------------------
//
// A thread that ends holding robust mutexes has them marked OWNER_DIED, and
// a waiter woken, whether it called pthread_exit or its process was killed.
// One it had let go of, but not yet woken a waiter for, gets that wakeup.

#define FUTEX_WAITERS    0x8000'0000u
#define FUTEX_OWNER_DIED 0x4000'0000u
#define FUTEX_TID_MASK   0x3fff'ffffu
#define MAX_ROBUST_COUNT 2048 // entries walked, in case the list loops

struct robust_head {
    uintptr_t list;    // the first entry; the list comes back to &head->list
    long offset;       // from an entry to its futex word
    uintptr_t pending; // the entry being taken or let go
};

static void release_robust_word(uintptr_t word, int tid, bool is_pending) {
    // Check the word is one we may touch
    uint32_t value, new_value;
    if (word % sizeof(value) ||
        uaccess_fault_in((void *)word, sizeof(value), true) != 0) {
        return;
    }

    // Still ours: set OWNER_DIED, keep WAITERS
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    bool is_ok = __uaccess_copy(&value, (void *)word, sizeof(value)) == 0;
    bool is_ours = is_ok && (value & FUTEX_TID_MASK) == (uint32_t)tid;
    if (is_ours) {
        new_value = (value & FUTEX_WAITERS) | FUTEX_OWNER_DIED;
        is_ok =
            __uaccess_copy((void *)word, &new_value, sizeof(new_value)) == 0;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    if (!is_ok) {
        return;
    }

    // Wake one waiter
    bool has_waiters = is_ours && (value & FUTEX_WAITERS);
    // and it died before its own FUTEX_WAKE
    bool was_let_go = is_pending && value == 0;
    if (has_waiters || was_let_go) {
        wake_waiters(get_key((uint32_t *)word, false), 1,
                     FUTEX_BITSET_MATCH_ANY);
    }
}

void futex_exit_robust(struct thread *thread) {
    // Read the list's head from the user
    struct robust_head head;
    uintptr_t head_addr = thread->robust_list;
    if (!head_addr ||
        copy_from_user(&head, (void *)head_addr, sizeof(head)) != 0) {
        return;
    }

    // Walk each mutex still held
    uintptr_t entry = head.list;
    for (int i = 0; entry && entry != head_addr && i < MAX_ROBUST_COUNT; i++) {
        uintptr_t next;
        if (copy_from_user(&next, (void *)entry, sizeof(next)) != 0) {
            break;
        }
        if (entry != head.pending) {
            release_robust_word(entry + (uintptr_t)head.offset,
                                thread->user_tid, false);
        }
        entry = next;
    }

    // And the one being taken or let go
    if (head.pending) {
        release_robust_word(head.pending + (uintptr_t)head.offset,
                            thread->user_tid, true);
    }
}

long sys_get_robust_list(long tid, uintptr_t *user_head, size_t *user_len) {
    // Find the thread
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct thread *thread = tid ? proc_find_thread_locked(tid) : curthread;
    uintptr_t head = thread ? thread->robust_list : 0;
    bool is_ours = thread && thread->proc == curproc();
    spin_unlock_irqrestore(&sched_lock, flags);
    if (!thread) {
        return -ESRCH;
    }
    if (!is_ours) {
        return -EPERM;
    }

    // Copy the answer out
    size_t len = sizeof(struct robust_head);
    if (copy_to_user(user_head, &head, sizeof(head)) != 0 ||
        copy_to_user(user_len, &len, sizeof(len)) != 0) {
        return -EFAULT;
    }
    return 0;
}

long sys_set_robust_list(uintptr_t head, size_t len) {
    if (len != sizeof(struct robust_head)) {
        return -EINVAL; // the one layout there is
    }
    curthread->robust_list = head;
    return 0;
}
