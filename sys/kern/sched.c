#include <stdint.h>

#include <cpu.h>
#include <errno.h>
#include <ktime.h>
#include <mutex.h>
#include <printf.h>
#include <proc.h>
#include <sched.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>

#include "cpufunc.h"
#include "irq.h"
#include "pmap.h"
#include "switch.h"
#include "user.h"

struct runqueue {
    struct thread *head;
    struct thread *tail;
};

struct spinlock sched_lock;

static struct runqueue runqs[SCHED_PRIO_LEVELS];
static uint64_t runq_bitmap[(SCHED_PRIO_LEVELS + 63) / 64];

int sched_get_priority_min(int policy) { return policy == SCHED_OTHER ? 0 : 1; }

int sched_get_priority_max(int policy) {
    return policy == SCHED_OTHER ? 0 : SCHED_PRIO_MAX;
}

// A CPU to look at its run queue again, which it does at its trap exit.
static void kick(struct cpu *cpu) { cpu->need_resched = true; }

static int get_running_priority(const struct cpu *cpu) {
    return !cpu->thread || cpu->thread == cpu->idle ? -1
                                                    : cpu->thread->priority;
}

static void runq_unlink(struct thread *thread) {
    struct runqueue *runq = &runqs[thread->priority];

    // Unlink it
    if (thread->prev) {
        thread->prev->next = thread->next;
    } else {
        runq->head = thread->next;
    }
    if (thread->next) {
        thread->next->prev = thread->prev;
    } else {
        runq->tail = thread->prev;
    }

    // Empty now: clear its bit
    if (!runq->head) {
        runq_bitmap[thread->priority / 64] &=
            ~(1ULL << (thread->priority % 64));
    }

    thread->next = nullptr;
    thread->prev = nullptr;
}

static int runq_find_highest() {
    for (int word = (SCHED_PRIO_LEVELS + 63) / 64 - 1; word >= 0; word--) {
        if (runq_bitmap[word]) {
            return word * 64 + (63 - __builtin_clzll(runq_bitmap[word]));
        }
    }
    return -1;
}

void sched_set_priority(struct thread *thread, int priority) {
    if (thread->priority == priority) {
        return;
    }

    if (thread->state == THREAD_READY && thread != curcpu()->idle) {
        runq_unlink(thread);
        thread->priority = priority;
        sched_enqueue(thread);
        return;
    }

    thread->priority = priority;
    if (thread->state == THREAD_RUNNING && runq_find_highest() > priority) {
        for (int i = 0; i < cpu_count; i++) {
            if (cpus[i].thread == thread) {
                kick(&cpus[i]);
            }
        }
    }
}

// With sched_lock held, so thread cannot go meanwhile; sched_preempt is then
// the caller's.
int sched_setscheduler_locked(struct thread *thread, int policy, int priority) {
    if (policy != SCHED_OTHER && policy != SCHED_FIFO && policy != SCHED_RR) {
        return -1;
    }
    if (priority < sched_get_priority_min(policy) ||
        priority > sched_get_priority_max(policy)) {
        return -1;
    }
    thread->policy = policy;
    thread->base_priority = priority;
    mutex_update_priority(thread);
    return 0;
}

int sched_setscheduler(struct thread *thread, int policy, int priority) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    int err = sched_setscheduler_locked(thread, policy, priority);
    spin_unlock_irqrestore(&sched_lock, flags);
    if (!err) {
        sched_preempt();
    }
    return err;
}

// At the tail, with a whole quantum to come.
static void runq_append(struct thread *thread) {
    struct runqueue *runq = &runqs[thread->priority];
    thread->slice = SCHED_QUANTUM;

    // Put it at the tail
    thread->state = THREAD_READY;
    thread->next = nullptr;
    thread->prev = runq->tail;

    if (runq->tail) {
        runq->tail->next = thread;
    } else {
        runq->head = thread;
    }
    runq->tail = thread;

    // Set its bit
    runq_bitmap[thread->priority / 64] |= 1ULL << (thread->priority % 64);
}

// At the head, with what is left of its quantum.
static void runq_prepend(struct thread *thread) {
    struct runqueue *runq = &runqs[thread->priority];

    // Put it at the head
    thread->state = THREAD_READY;
    thread->prev = nullptr;
    thread->next = runq->head;

    if (runq->head) {
        runq->head->prev = thread;
    } else {
        runq->tail = thread;
    }
    runq->head = thread;

    // Set its bit
    runq_bitmap[thread->priority / 64] |= 1ULL << (thread->priority % 64);
}

// Tell the CPU running the least, if that is less than priority, and it is not
// told already: this one on a tie.
static void kick_for(int priority) {
    struct cpu *best = nullptr;
    for (int i = -1; i < cpu_count; i++) {
        struct cpu *cpu = i < 0 ? curcpu() : &cpus[i];
        if (cpu->thread && !cpu->need_resched &&
            (!best || get_running_priority(cpu) < get_running_priority(best))) {
            best = cpu;
        }
    }
    if (best && get_running_priority(best) < priority) {
        kick(best);
    }
}

void sched_enqueue(struct thread *thread) {
    runq_append(thread);
    kick_for(thread->priority);
}

static struct thread *runq_take_highest() {
    int priority = runq_find_highest();
    if (priority < 0) {
        return nullptr;
    }

    struct thread *thread = runqs[priority].head;
    runq_unlink(thread);
    return thread;
}

// Give this CPU from prev to next; it returns when prev is given a CPU again.
static void switch_to(struct thread *prev, struct thread *next) {
    struct cpu *cpu = curcpu();
    cpu->thread = next;
    if (next->stack) {
        context_set_kstack((uint64_t)next->stack + next->stack_size);
    }
    pmap_activate(next->pmap ? next->pmap : &kernel_pmap);
    context_set_tls(next->tls);
    context_fpu_switch(prev, next);
    time_count_switch(prev, next);
    context_switch(&prev->rsp, next->rsp);

    // Back on a CPU, maybe another one
    thread_reap();
}

void schedule() {
    struct cpu *cpu = curcpu();
    struct thread *prev = cpu->thread;

    // Put it back in the queue, if still runnable: at the head, if only cut
    // short
    if (prev->state == THREAD_RUNNING) {
        prev->state = THREAD_READY;
        // not sched_enqueue: no other CPU need hear of it
        if (prev != cpu->idle) {
            if (prev->slice) {
                runq_prepend(prev);
            } else {
                runq_append(prev);
            }
        }
    }

    // Take the highest priority, or idle
    struct thread *next = runq_take_highest();
    if (!next) {
        next = cpu->idle;
    }

    // Run it
    cpu->need_resched = false;
    next->state = THREAD_RUNNING;

    if (next != prev) {
        switch_to(prev, next);
    }
}

void sched_unlock_new_thread() {
    spin_unlock(&sched_lock);
    irq_enable();
}

void sched_handle_tick() {
    if (!curthread) {
        return; // timer is running but the scheduler is not up yet
    }

    if (curthread->policy == SCHED_FIFO) {
        return;
    }

    if (curthread->slice > 0 && --curthread->slice == 0) {
        curcpu()->need_resched = true;
    }
}

void sched_preempt() {
    if (!curthread || !curcpu()->need_resched) {
        return;
    }

    uint64_t flags = spin_lock_irqsave(&sched_lock);
    if (curcpu()->need_resched) {
        schedule();
    }
    spin_unlock_irqrestore(&sched_lock, flags);
}

// What runs when nothing else can: the CPU asleep until the next interrupt.
static void *idle_loop(void *arg) {
    (void)arg;

    while (1) {
        thread_reap();
        cpu_idle();
    }
}

void sched_init() {
    struct cpu *cpu = curcpu();

    // Set up the lock
    spin_lock_init(&sched_lock, "sched");

    // Set up CPU 0
    cpu->id = 0;
    cpu->need_resched = false;

    // Empty the queues
    for (int i = 0; i < SCHED_PRIO_LEVELS; i++) {
        runqs[i].head = nullptr;
        runqs[i].tail = nullptr;
    }
    for (unsigned i = 0; i < sizeof(runq_bitmap) / sizeof(*runq_bitmap); i++) {
        runq_bitmap[i] = 0;
    }

    // Make the running code the main thread
    struct thread *main =
        thread_alloc("main", nullptr, nullptr, SCHED_OTHER, 0);
    main->state = THREAD_RUNNING;
    main->slice = SCHED_QUANTUM;
    cpu->thread = main;

    // Make the idle thread
    cpu->idle = thread_alloc("idle", idle_loop, nullptr, SCHED_OTHER, 0);
    cpu->idle->state = THREAD_READY;

    printf("sched: initialized\n");
}

struct k_sched_param {
    int32_t priority;
};

// Root may change any process, others those of their own user.
static bool can_change(const struct proc *proc) {
    uid_t euid = curproc()->cred.euid;
    return euid == 0 || euid == proc->cred.ruid || euid == proc->cred.euid;
}

// The thread tid names, if the caller may change it; 0 means the caller. With
// sched_lock held, which keeps it from going while the caller looks at it.
static long find_target_locked(long tid, struct thread **found, bool change) {
    struct thread *thread = tid ? proc_find_thread_locked(tid) : curthread;
    *found = thread;
    if (!thread) {
        return -ESRCH;
    }
    if (change && !can_change(thread->proc)) {
        return -EPERM;
    }
    return 0;
}

// Only whether there is such a thread, and whether the caller may change it.
static long check_target(long tid, bool change) {
    struct thread *thread;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    long err = find_target_locked(tid, &thread, change);
    spin_unlock_irqrestore(&sched_lock, flags);
    return err;
}

// With sched_lock held. What is wrong with the request comes before who asks.
static long set_policy_locked(struct thread *thread, long policy,
                              int priority) {
    if (policy != SCHED_OTHER && policy != SCHED_FIFO && policy != SCHED_RR) {
        return -EINVAL;
    }
    if (priority < sched_get_priority_min(policy) ||
        priority > sched_get_priority_max(policy)) {
        return -EINVAL;
    }
    if (policy != SCHED_OTHER && curproc()->cred.euid != 0) {
        return -EPERM; // real time is root's
    }
    return sched_setscheduler_locked(thread, policy, priority) ? -EINVAL : 0;
}

long sys_sched_setscheduler(long tid, long policy,
                            const struct k_sched_param *user_param, bool keep) {
    // Read the parameter
    struct k_sched_param param;
    struct thread *thread;
    if (tid < 0 || !user_param) {
        return -EINVAL;
    }
    if (copy_from_user(&param, user_param, sizeof(param)) != 0) {
        return -EFAULT;
    }

    // Check it, then set it
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    long err = find_target_locked(tid, &thread, true);
    if (!err) {
        err = set_policy_locked(thread, keep ? thread->policy : policy,
                                param.priority);
    }
    spin_unlock_irqrestore(&sched_lock, flags);

    // Preempt, if need be
    if (!err) {
        sched_preempt();
    }
    return err;
}

long sys_sched_get(long tid, struct k_sched_param *user_param, int which) {
    struct thread *thread;
    if (tid < 0) {
        return -EINVAL;
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    long err = find_target_locked(tid, &thread, false);
    int policy = err ? 0 : thread->policy,
        priority = err ? 0 : thread->base_priority;
    spin_unlock_irqrestore(&sched_lock, flags);
    if (err) {
        return err;
    }
    if (which == 0) {
        return policy;
    }
    struct k_sched_param param = {priority};
    return copy_to_user(user_param, &param, sizeof(param));
}

// Every CPU, for any thread: none is kept to some; a mask naming none of them
// is refused.
long sys_sched_affinity(long tid, unsigned long len, uint64_t *user_mask,
                        bool set) {
    long err = tid < 0 ? -ESRCH : check_target(tid, set);
    if (err) {
        return err;
    }
    uint64_t online = cpu_count == 64 ? ~0ULL : (1ULL << cpu_count) - 1;
    if (set) {
        uint64_t mask = 0;
        if (copy_from_user(&mask, user_mask, len < 8 ? len : 8) != 0) {
            return -EFAULT;
        }
        return mask & online ? 0 : -EINVAL;
    }
    if (len < 8 || len % 8) {
        return -EINVAL;
    }
    err = copy_to_user(user_mask, &online, 8);
    return err ? err : 8;
}

long sys_sched_rr_get_interval(long tid, struct k_timespec *user_ts) {
    long err = check_target(tid, false);
    if (err) {
        return err;
    }
    struct k_timespec ts = {0, (int64_t)SCHED_QUANTUM * TICK_NS};
    return copy_to_user(user_ts, &ts, sizeof(ts));
}

// Nice values are kept, though every SCHED_OTHER thread runs alike.
#define PRIO_PROCESS 0
#define PRIO_PGRP    1
#define PRIO_USER    2

// Whether which and who name this process; a who of 0 is the caller's own.
static bool is_named(const struct proc *proc, long which, long who) {
    const struct proc *self = curproc();
    switch (which) {
    case PRIO_PROCESS:
        return proc->pid == (who ? who : self->pid);
    case PRIO_PGRP:
        return proc->pgid == (who ? who : self->pgid);
    default:
        return proc->cred.ruid == (uid_t)(who ? who : self->cred.ruid);
    }
}

static long set_nice(struct proc *proc, long nice) {
    // Keep it from -20 to 19
    int new_nice = nice < -20 ? -20 : nice > 19 ? 19 : nice;

    // Allowed? Only root makes a process less nice
    if (!can_change(proc)) {
        return -EPERM;
    }
    if (new_nice < proc->nice && curproc()->cred.euid != 0) {
        return -EACCES;
    }

    proc->nice = new_nice;
    return 0;
}

long sys_priority(long which, long who, long nice, bool set) {
    if (which != PRIO_PROCESS && which != PRIO_PGRP && which != PRIO_USER) {
        return -EINVAL;
    }

    // Set each process that matches, or find the highest priority among them
    bool found = false;
    long best = 0, err = 0;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->state != PROC_ALIVE || !is_named(proc, which, who)) {
            continue;
        }
        found = true;
        if (set) {
            long result = set_nice(proc, nice);
            err = result ? result : err;
        } else if (20 - proc->nice > best) {
            best = 20 - proc->nice; // Linux's 40..1
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);

    // Return the result
    if (!found) {
        return -ESRCH;
    }
    return set ? err : best;
}

long sys_sched_get_priority_max(long policy) {
    return policy >= 0 && policy <= 2 ? sched_get_priority_max(policy)
                                      : -EINVAL;
}

long sys_sched_get_priority_min(long policy) {
    return policy >= 0 && policy <= 2 ? sched_get_priority_min(policy)
                                      : -EINVAL;
}

long sys_sched_yield() {
    thread_yield();
    return 0;
}
