#include <stdint.h>

#include <mutex.h>
#include <printf.h>
#include <sched.h>
#include <spinlock.h>
#include <thread.h>
#include <waitq.h>

#define PI_MAX_DEPTH 16 // bounds the walk if the lock graph has a cycle

void mutex_init(struct mutex *mutex) {
    mutex->word = 0;
    mutex->held_next = nullptr;
    mutex->listed = false;
    waitq_init(&mutex->waiters);
}

static struct thread *get_owner(const struct mutex *mutex) {
    return (struct thread *)(__atomic_load_n(&mutex->word, __ATOMIC_RELAXED) &
                             ~MUTEX_WAITERS);
}

// On the owner's list, which priority inheritance walks: those with waiters
// only.
static void add_to_held(struct mutex *mutex, struct thread *owner) {
    if (!mutex->listed) {
        mutex->held_next = owner->held_mutexes;
        owner->held_mutexes = mutex;
        mutex->listed = true;
    }
}

static int get_inherited_priority(struct thread *thread) {
    int priority = thread->base_priority;
    for (struct mutex *mutex = thread->held_mutexes; mutex;
         mutex = mutex->held_next) {
        for (struct thread *waiter = mutex->waiters.head; waiter;
             waiter = waiter->next) {
            if (waiter->priority > priority) {
                priority = waiter->priority;
            }
        }
    }
    return priority;
}

void mutex_update_priority(struct thread *thread) {
    for (int depth = 0; thread && depth < PI_MAX_DEPTH; depth++) {
        int priority = get_inherited_priority(thread);
        if (priority == thread->priority) {
            return;
        }
        sched_set_priority(thread, priority);
        thread = thread->blocked_on ? get_owner(thread->blocked_on) : nullptr;
    }
}

static void lend_priority(struct mutex *mutex, int priority) {
    for (int depth = 0; mutex && get_owner(mutex) && depth < PI_MAX_DEPTH;
         depth++) {
        struct thread *owner = get_owner(mutex);
        if (owner->priority >= priority) {
            return;
        }
        sched_set_priority(owner, priority);
        mutex = owner->blocked_on;
    }
}

static void remove_from_held(struct thread *thread, struct mutex *mutex) {
    for (struct mutex **link = &thread->held_mutexes; *link;
         link = &(*link)->held_next) {
        if (*link == mutex) {
            *link = mutex->held_next;
            break;
        }
    }
    mutex->held_next = nullptr;
    mutex->listed = false;
}

// sched_lock held: the owner's release, seeing the bit, comes here too.
static void acquire(struct mutex *mutex) {
    struct thread *self = curthread;
    while (1) {
        // Free: take it
        uintptr_t word = __atomic_load_n(&mutex->word, __ATOMIC_RELAXED);
        if (!word) {
            uintptr_t mine =
                (uintptr_t)self | (mutex->waiters.head ? MUTEX_WAITERS : 0);
            if (__atomic_compare_exchange_n(&mutex->word, &word, mine, 0,
                                            __ATOMIC_ACQUIRE,
                                            __ATOMIC_RELAXED)) {
                break;
            }
            continue;
        }

        // Held: mark that someone waits
        if (!(word & MUTEX_WAITERS) &&
            !__atomic_compare_exchange_n(&mutex->word, &word,
                                         word | MUTEX_WAITERS, 0,
                                         __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            continue; // released, or taken, meanwhile
        }

        // Lend our priority, and sleep
        add_to_held(mutex, (struct thread *)(word & ~MUTEX_WAITERS));
        self->blocked_on = mutex;
        lend_priority(mutex, self->priority);
        waitq_sleep(&mutex->waiters);
    }

    // Ours now
    self->blocked_on = nullptr;
    if (mutex->waiters.head) {
        add_to_held(mutex, self);
    }
    mutex_update_priority(self); // pick up any remaining waiters
}

static void release(struct mutex *mutex) {
    if (mutex->listed) {
        remove_from_held(curthread, mutex);
    }
    __atomic_store_n(&mutex->word, 0, __ATOMIC_RELEASE);
    waitq_wakeup_one(&mutex->waiters);
    mutex_update_priority(curthread); // drop what those waiters lent us
}

static bool check_owner(struct mutex *mutex, const char *action) {
    if (get_owner(mutex) == curthread) {
        return true;
    }
    printf("mutex: thread %d (%s) %s a mutex it does not hold\n",
           curthread->tid, curthread->name, action);
    return false;
}

void mutex_lock(struct mutex *mutex) {
    // Free: take it at once
    uintptr_t free = 0;
    if (__atomic_compare_exchange_n(&mutex->word, &free, (uintptr_t)curthread,
                                    0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        return;
    }

    // Else sleep for it
    uint64_t flags = spin_lock_irqsave(&sched_lock);

    if (get_owner(mutex) == curthread) {
        printf("mutex: thread %d (%s) relocked a mutex it already holds\n",
               curthread->tid, curthread->name);
    } else {
        acquire(mutex);
    }

    spin_unlock_irqrestore(&sched_lock, flags);
}

bool mutex_trylock(struct mutex *mutex) {
    uintptr_t free = 0;
    return __atomic_compare_exchange_n(&mutex->word, &free,
                                       (uintptr_t)curthread, 0,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

void mutex_unlock(struct mutex *mutex) {
    uintptr_t mine = (uintptr_t)curthread;
    if (__atomic_compare_exchange_n(&mutex->word, &mine, 0, 0, __ATOMIC_RELEASE,
                                    __ATOMIC_RELAXED)) {
        return; // no one waiting
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    if (check_owner(mutex, "released")) {
        release(mutex);
    }
    spin_unlock_irqrestore(&sched_lock, flags);

    sched_preempt();
}

void cond_init(struct cond *cond) { waitq_init(&cond->waiters); }

void cond_wait(struct cond *cond, struct mutex *mutex) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);

    if (check_owner(mutex, "waited on a cond with")) {
        release(mutex);
        waitq_sleep(&cond->waiters);
        acquire(mutex);
    }

    spin_unlock_irqrestore(&sched_lock, flags);
}

void cond_signal(struct cond *cond) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    waitq_wakeup_one(&cond->waiters);
    spin_unlock_irqrestore(&sched_lock, flags);

    sched_preempt();
}

void cond_broadcast(struct cond *cond) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    waitq_wakeup_all(&cond->waiters);
    spin_unlock_irqrestore(&sched_lock, flags);

    sched_preempt();
}
