#include <stddef.h>
#include <stdint.h>

#include <kmalloc.h>
#include <memset.h>
#include <panic.h>
#include <printf.h>
#include <sched.h>
#include <spinlock.h>
#include <thread.h>

#include "irq.h"
#include "switch.h"

static struct spinlock zombie_lock = {.name = "zombie"};

static struct thread *zombies;
static tid_t next_tid = 1;

static void set_name(struct thread *thread, const char *name) {
    size_t i = 0;
    for (; name[i] != '\0' && i < THREAD_NAME_MAX - 1; i++) {
        thread->name[i] = name[i];
    }
    thread->name[i] = '\0';
}

static void thread_start() {
    sched_unlock_new_thread();

    struct thread *thread = curthread;
    thread_exit(thread->entry(thread->arg));
}

struct thread *thread_alloc(const char *name, thread_entry_t entry, void *arg,
                            int policy, int priority) {
    struct thread *thread = kmalloc(sizeof(*thread));
    if (!thread) {
        return nullptr;
    }
    memset(thread, 0, sizeof(*thread));

    uint64_t flags = spin_lock_irqsave(&zombie_lock);
    thread->tid = next_tid++;
    spin_unlock_irqrestore(&zombie_lock, flags);

    thread->state = THREAD_BLOCKED; // not runnable until a caller says so
    thread->policy = policy;
    thread->priority = priority;
    thread->base_priority = priority;
    thread->slice = SCHED_QUANTUM;
    thread->entry = entry;
    thread->arg = arg;
    set_name(thread, name);
    waitq_init(&thread->joiners);

    if (!entry) {
        return thread;
    }

    thread->stack_size = THREAD_STACK_SIZE;
    thread->stack = kmalloc(thread->stack_size);
    if (!thread->stack) {
        kfree(thread);
        return nullptr;
    }

    thread->rsp = context_init((uint8_t *)thread->stack + thread->stack_size,
                               thread_start);
    return thread;
}

struct thread *thread_create(const char *name, thread_entry_t entry, void *arg,
                             int policy, int priority) {
    if (priority < sched_get_priority_min(policy) ||
        priority > sched_get_priority_max(policy)) {
        return nullptr;
    }

    struct thread *thread = thread_alloc(name, entry, arg, policy, priority);
    if (!thread) {
        return nullptr;
    }

    uint64_t flags = spin_lock_irqsave(&sched_lock);
    sched_enqueue(thread);
    spin_unlock_irqrestore(&sched_lock, flags);

    return thread;
}

void thread_yield() {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    curthread->slice = 0; // to the tail of its queue
    schedule();
    spin_unlock_irqrestore(&sched_lock, flags);
}

// Caller holds sched_lock.
static void add_zombie(struct thread *thread) {
    uint64_t flags = spin_lock_irqsave(&zombie_lock);
    thread->next = zombies;
    zombies = thread;
    spin_unlock_irqrestore(&zombie_lock, flags);
}

void thread_exit(void *retval) {
    spin_lock_irqsave(&sched_lock); // handed to the next thread
    thread_exit_locked(retval);
}

void thread_exit_locked(void *retval) {
    curthread->retval = retval;
    curthread->state = THREAD_ZOMBIE;
    if (curthread->detached) {
        add_zombie(curthread);
    } else {
        waitq_wakeup_all(&curthread->joiners);
    }

    schedule();

    panic("thread: exited thread was rescheduled");
}

int thread_join(struct thread *thread, void **retval) {
    if (thread == curthread) {
        return -1;
    }

    uint64_t flags = spin_lock_irqsave(&sched_lock);

    // A second joiner would find thread already freed; POSIX leaves that
    // undefined, so only the first is honored.
    if (thread->detached || thread->joiners.head) {
        spin_unlock_irqrestore(&sched_lock, flags);
        return -1;
    }

    // Wait for it to end
    while (thread->state != THREAD_ZOMBIE) {
        waitq_sleep(&thread->joiners);
    }
    if (retval) {
        *retval = thread->retval;
    }
    add_zombie(thread);

    spin_unlock_irqrestore(&sched_lock, flags);

    // Free it
    thread_reap();
    return 0;
}

int thread_detach(struct thread *thread) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);

    bool ok = !thread->detached;
    if (ok) {
        thread->detached = true;
        if (thread->state == THREAD_ZOMBIE) {
            add_zombie(thread);
        }
    }

    spin_unlock_irqrestore(&sched_lock, flags);
    return ok ? 0 : -1;
}

// One that never ran.
void thread_free(struct thread *thread) {
    kfree(thread->stack);
    kfree(thread);
}

// Take one of the threads that exited off the list; nullptr if there is none.
static struct thread *take_zombie() {
    uint64_t flags = spin_lock_irqsave(&zombie_lock);
    struct thread *zombie = zombies;
    if (zombie) {
        zombies = zombie->next;
    }
    spin_unlock_irqrestore(&zombie_lock, flags);
    return zombie;
}

// The stacks and records of those that exited, which they could not free
// themselves.
void thread_reap() {
    struct thread *zombie;
    while ((zombie = take_zombie())) {
        kfree(zombie->stack);
        kfree(zombie);
    }
}
