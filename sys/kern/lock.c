#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <kmalloc.h>
#include <lock.h>
#include <proc.h>
#include <sched.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

// Record locks on a vnode, owned by a process (gone at any close of the file)
// or, as F_OFD_ asks, by an open file description (gone when it is last
// closed).

#define F_RDLCK 0
#define F_WRLCK 1
#define F_UNLCK 2

// a range's last byte: the file's, however far it grows
#define NO_END UINT64_MAX
// processes waiting for each other, looked through for a deadlock
#define MAX_WAIT_HOPS 64

struct byte_range {
    uint64_t first, last;
};

struct lock {
    struct lock *next;
    const void *owner; // a struct proc, or with is_ofd a struct file
    bool is_ofd;
    int type;
    struct byte_range range;
};

// What a program hands over, as its <fcntl.h> has it.
struct flock {
    int16_t type, whence;
    int64_t start, len;
    int32_t pid;
    int32_t padding;
};

static struct waitq lock_waiters; // every thread in an F_SETLKW

static bool is_overlapping(struct byte_range a, struct byte_range b) {
    return a.first <= b.last && b.first <= a.last;
}

// Finds a lock on the vnode that keeps wanted from being set.
static struct lock *find_conflict(struct vnode *vnode,
                                  const struct lock *wanted) {
    if (wanted->type == F_UNLCK) {
        return nullptr;
    }
    for (struct lock *lock = vnode->locks; lock; lock = lock->next) {
        bool is_shared = lock->type == F_RDLCK && wanted->type == F_RDLCK;
        if (lock->owner != wanted->owner && !is_shared &&
            is_overlapping(lock->range, wanted->range)) {
            return lock;
        }
    }
    return nullptr;
}

// Whether proc would wait for itself if it waited for blocker.
static bool would_deadlock(const struct proc *proc,
                           const struct proc *blocker) {
    for (int hops = 0; blocker && hops < MAX_WAIT_HOPS; hops++) {
        if (blocker == proc) {
            return true;
        }
        blocker = blocker->lock_blocker;
    }
    return false;
}

// Wakes everyone waiting, to look again: until they have, they wait for nobody.
static void wake_waiters() {
    for (struct thread *thread = lock_waiters.head; thread;
         thread = thread->next) {
        thread->proc->lock_blocker = nullptr;
    }
    waitq_wakeup_all(&lock_waiters);
}

// Works out the bytes that whence, start and len mean.
static long get_range(const struct file *file, const struct flock *flock,
                      struct byte_range *range) {
    // Find what start counts from
    int64_t base;
    switch (flock->whence) {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = file->offset;
        break;
    case SEEK_END:
        base = file->vnode->size;
        break;
    default:
        return -EINVAL;
    }
    int64_t start, len = flock->len;
    if (__builtin_add_overflow(base, flock->start, &start)) {
        return -EOVERFLOW;
    }

    // A negative length: the bytes before start
    if (len < 0) {
        int64_t first;
        if (__builtin_add_overflow(start, len, &first) || first < 0) {
            return -EINVAL;
        }
        *range = (struct byte_range){first, start - 1};
        return 0;
    }

    // Else the bytes from start on
    if (start < 0) {
        return -EINVAL;
    }
    if (len == 0) {
        *range = (struct byte_range){start, NO_END};
        return 0;
    }
    int64_t last;
    if (__builtin_add_overflow(start, len - 1, &last)) {
        return -EOVERFLOW;
    }
    *range = (struct byte_range){start, last};
    return 0;
}

// Lists of locks that are on no vnode: nodes ready for use, or to be freed.
static void push_lock(struct lock **list, struct lock *lock) {
    lock->next = *list;
    *list = lock;
}

static struct lock *pop_lock(struct lock **list) {
    struct lock *lock = *list;
    *list = lock->next;
    return lock;
}

static void free_locks(struct lock *list) {
    while (list) {
        kfree(pop_lock(&list));
    }
}

// Takes the owner's locks off a range, splitting what straddles it.
static void clear_range(struct vnode *vnode, const void *owner,
                        struct byte_range range, struct lock **spares) {
    struct lock **link = &vnode->locks;
    while (*link) {
        struct lock *lock = *link;
        if (lock->owner != owner || !is_overlapping(lock->range, range)) {
            link = &lock->next;
            continue;
        }
        bool has_left = lock->range.first < range.first;
        bool has_right = lock->range.last > range.last;
        if (!has_left && !has_right) {
            *link = lock->next;
            push_lock(spares, lock);
            continue;
        }

        // Keep what is left of the range, what is right of it, or both
        if (has_left && has_right) {
            struct lock *right = pop_lock(spares);
            *right = *lock;
            right->range.first = range.last + 1;
            lock->range.last = range.first - 1;
            lock->next = right;
            return; // it held the whole range: no other of the owner's is in it
        }
        if (has_left) {
            lock->range.last = range.first - 1;
        } else {
            lock->range.first = range.last + 1;
        }
        link = &lock->next;
    }
}

// Whether two ranges overlap or follow each other without a gap.
static bool is_touching(struct byte_range a, struct byte_range b) {
    return (a.last == NO_END || a.last + 1 >= b.first) &&
           (b.last == NO_END || b.last + 1 >= a.first);
}

// Adds a lock, joined with its owner's of the same type around it, so F_GETLK
// reports it whole.
static void add_lock(struct vnode *vnode, struct lock *added,
                     struct lock **spares) {
    struct lock **link = &vnode->locks;
    while (*link) {
        struct lock *lock = *link;
        bool is_alike =
            lock->owner == added->owner && lock->type == added->type;
        if (!is_alike || !is_touching(lock->range, added->range)) {
            link = &lock->next;
            continue;
        }
        if (lock->range.first < added->range.first) {
            added->range.first = lock->range.first;
        }
        if (lock->range.last > added->range.last) {
            added->range.last = lock->range.last;
        }
        *link = lock->next;
        push_lock(spares, lock);
    }
    push_lock(&vnode->locks, added);
}

// Puts wanted in the place of what its owner has there; F_UNLCK only takes that
// off. spares has two locks this may use, and gets those no longer used.
static void set_lock(struct vnode *vnode, const struct lock *wanted,
                     struct lock **spares) {
    clear_range(vnode, wanted->owner, wanted->range, spares);
    if (wanted->type != F_UNLCK) {
        struct lock *added = pop_lock(spares);
        *added = *wanted;
        add_lock(vnode, added, spares);
    }
}

// F_GETLK's answer: the lock in the way, or none.
static void report_conflict(struct flock *flock, const struct lock *conflict) {
    if (!conflict) {
        flock->type = F_UNLCK;
        return;
    }
    struct byte_range range = conflict->range;
    const struct proc *owner = conflict->owner;

    *flock = (struct flock){
        .type = conflict->type,
        .whence = SEEK_SET,
        .start = range.first,
        .len = range.last == NO_END ? 0 : range.last - range.first + 1,
        .pid = conflict->is_ofd ? -1 : owner->pid,
    };
}

// Sleeps until some lock goes; a deadlock is refused, and a signal ends it.
static long wait_for_change(const struct lock *wanted,
                            const struct lock *conflict) {
    // Only between processes: a description's locks have none to follow
    struct proc *proc = curproc();
    bool has_two_processes = !wanted->is_ofd && !conflict->is_ofd;
    if (has_two_processes) {
        if (would_deadlock(proc, conflict->owner)) {
            return -EDEADLK;
        }
        proc->lock_blocker = conflict->owner;
    }
    int is_interrupted = waitq_sleep_intr(&lock_waiters);
    proc->lock_blocker = nullptr;
    return is_interrupted ? -ERESTARTSYS : 0;
}

// Sets a lock, or with F_UNLCK takes it off; can_wait: waits for those in the
// way.
static long acquire_lock(struct vnode *vnode, const struct lock *wanted,
                         bool can_wait) {
    // Get two locks ready: a split may need one more
    struct lock *spares = nullptr;
    for (int i = 0; i < 2; i++) {
        struct lock *lock = kmalloc(sizeof(*lock));
        if (!lock) {
            free_locks(spares);
            return -ENOLCK;
        }
        push_lock(&spares, lock);
    }

    // Wait until nothing is in the way, or give up
    long error = 0;
    const struct lock *conflict;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (!error && (conflict = find_conflict(vnode, wanted))) {
        error = can_wait ? wait_for_change(wanted, conflict) : -EAGAIN;
    }

    // Set it; some that wait may fit now
    if (!error) {
        set_lock(vnode, wanted, &spares);
        wake_waiters();
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    free_locks(spares);
    return error;
}

// The command that an F_OFD_ one is for locks of a description; any other is
// itself.
static long get_plain_command(long cmd) {
    switch (cmd) {
    case F_OFD_GETLK:
        return F_GETLK;
    case F_OFD_SETLK:
        return F_SETLK;
    case F_OFD_SETLKW:
        return F_SETLKW;
    }
    return cmd;
}

long lock_run_fcntl(struct file *file, long cmd, struct flock *user_flock) {
    // Copy it in: a file with a vnode, a known type
    struct flock flock;
    if (copy_from_user(&flock, user_flock, sizeof(flock)) != 0) {
        return -EFAULT;
    }
    if (!file->vnode) {
        return -EINVAL; // a pipe or the like
    }
    if (flock.type != F_RDLCK && flock.type != F_WRLCK &&
        flock.type != F_UNLCK) {
        return -EINVAL;
    }

    // Find who is to own it
    long plain_cmd = get_plain_command(cmd);
    bool is_ofd = plain_cmd != cmd;
    if (is_ofd && flock.pid != 0) {
        return -EINVAL; // as POSIX asks of these
    }
    struct lock wanted = {.is_ofd = is_ofd, .type = flock.type};
    wanted.owner = curproc();
    if (is_ofd) {
        wanted.owner = file;
    }

    // Check the file was opened for it
    int access = file->flags & O_ACCMODE;
    bool is_denied = (flock.type == F_RDLCK && access == O_WRONLY) ||
                     (flock.type == F_WRLCK && access == O_RDONLY);
    if (plain_cmd != F_GETLK && is_denied) {
        return -EBADF;
    }

    // Set the lock
    long error = get_range(file, &flock, &wanted.range);
    if (error) {
        return error;
    }
    if (plain_cmd != F_GETLK) {
        return acquire_lock(file->vnode, &wanted, plain_cmd == F_SETLKW);
    }

    // Or report who is in the way
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    report_conflict(&flock, find_conflict(file->vnode, &wanted));
    spin_unlock_irqrestore(&sched_lock, flags);
    return copy_to_user(user_flock, &flock, sizeof(flock)) != 0 ? -EFAULT : 0;
}

static void release_all(struct vnode *vnode, const void *owner) {
    // Take the owner's locks off the list
    struct lock *released = nullptr;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct lock **link = &vnode->locks;
    while (*link) {
        struct lock *lock = *link;
        if (lock->owner != owner) {
            link = &lock->next;
            continue;
        }
        *link = lock->next;
        push_lock(&released, lock);
    }
    if (released) {
        wake_waiters();
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    free_locks(released);
}

void lock_release_process(struct proc *proc, struct vnode *vnode) {
    release_all(vnode, proc);
}

void lock_release_description(struct file *file) {
    release_all(file->vnode, file);
}

#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8

// The record lock's type for a flock operation, or -1.
static int get_lock_type(int operation) {
    if (operation & LOCK_UN) {
        return F_UNLCK;
    }
    if (operation & LOCK_EX) {
        return F_WRLCK;
    }
    return operation & LOCK_SH ? F_RDLCK : -1;
}

// Whether file's description has a lock of another type than this.
static bool has_other_type(const struct file *file, int type) {
    bool has_other = false;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (struct lock *lock = file->vnode->locks; lock; lock = lock->next) {
        has_other |= lock->owner == file && lock->type != type;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return has_other;
}

// BSD's flock: whatever the file was opened for.
long lock_run_flock(struct file *file, int operation) {
    int type = get_lock_type(operation);
    if (!file->vnode || type < 0) {
        return -EINVAL;
    }

    // Of the other type till now: give that up first, or two going from
    // LOCK_SH to LOCK_EX would each wait for the other
    if (type != F_UNLCK && has_other_type(file, type)) {
        release_all(file->vnode, file);
    }

    // Take it, or give it up
    struct lock wanted = {
        .owner = file,
        .is_ofd = true,
        .type = type,
        .range = {0, NO_END},
    };
    return acquire_lock(file->vnode, &wanted, !(operation & LOCK_NB));
}
