#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memset.h>
#include <proc.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>
#include <waitq.h>

#include "user.h"

#define UNBLOCKABLE (SIGBIT(SIGKILL) | SIGBIT(SIGSTOP))

struct queued_signal {
    struct siginfo info;
    struct queued_signal *next;
};

// Where a signal waits: a thread's own set, or its process's.
struct signal_set {
    uint64_t *pending;
    struct siginfo *infos;
    struct queued_signal **queue;
};

static struct signal_set get_proc_set(struct proc *proc) {
    return (struct signal_set){&proc->sig_pending, proc->sig_infos,
                               &proc->sig_queue};
}

static struct signal_set get_thread_set(struct thread *thread) {
    return (struct signal_set){&thread->sig.pending, thread->sig.infos,
                               &thread->sig.queue};
}

static void drop_signal(struct proc *proc, struct signal_set set, int sig);

static bool is_valid_signal(long sig) { return sig > 0 && sig < NSIG; }

// SIGCONT's continuing happens when it is sent; delivered, it is nothing.
static bool is_ignored_by_default(int sig) {
    switch (sig) {
    case SIGCHLD:
    case SIGCONT:
    case SIGURG:
    case SIGWINCH:
        return true;
    default:
        return false;
    }
}

static bool is_stop_signal(int sig) {
    return sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU;
}

static uint64_t get_pending(struct thread *thread) {
    return thread->sig.pending | thread->proc->sig_pending;
}

static uint64_t get_deliverable(struct thread *thread) {
    return get_pending(thread) & ~thread->sig.blocked;
}

// Out of an interruptible sleep, to look at what came.
static void wake_thread(struct thread *thread) {
    if (thread->state == THREAD_BLOCKED && thread->sleep_queue) {
        waitq_remove(thread->sleep_queue, thread);
        thread->sleep_queue = nullptr;
        sched_enqueue(thread);
    }
}

void signal_kick_others_locked(struct proc *proc) {
    for (struct thread *thread = proc->threads; thread;
         thread = thread->proc_next) {
        if (thread != curthread) {
            wake_thread(thread);
        }
    }
    waitq_wakeup_all(&proc->stop_wait);
}

// The parent learns of a stop or a continue, unless SA_NOCLDSTOP.
static void tell_parent(struct proc *proc, int code, int status) {
    struct proc *parent = proc->parent;
    if (!parent) {
        return;
    }
    waitq_wakeup_all(&parent->child_exit);
    const struct sigaction *action = &parent->sig_actions[SIGCHLD];
    if (!(action->flags & SA_NOCLDSTOP)) {
        struct siginfo info = {.si_signo = SIGCHLD,
                               .si_code = code,
                               .pid = proc->pid,
                               .uid = proc->cred.ruid,
                               .status = status};
        signal_send_info_locked(parent, &info);
    }
}

static void continue_proc(struct proc *proc) {
    if (proc->stopped) {
        proc->stopped = false;
        proc->stop_unreported = false;
        proc->continue_unreported = true;
        waitq_wakeup_all(&proc->stop_wait);
        tell_parent(proc, CLD_CONTINUED, SIGCONT);
    }
}

bool signal_is_ignored_or_blocked(struct proc *proc, int sig) {
    return proc->sig_actions[sig].handler == SIG_IGN ||
           (curthread->sig.blocked & SIGBIT(sig));
}

static bool is_ignored(struct proc *proc, int sig) {
    uintptr_t handler = proc->sig_actions[sig].handler;
    if (proc->pid == 1 && handler == SIG_DFL) {
        return true; // init only gets the signals it asked for, as on Linux
    }
    if (sig == SIGKILL) {
        return false;
    }
    return handler == SIG_IGN ||
           (handler == SIG_DFL && is_ignored_by_default(sig));
}

// Ignored, so not kept; but one blocked, by target or by every thread, is:
// sigwait may want it. Not for init, which has no use for what it did not ask
// for.
static bool is_discarded(struct proc *proc, struct thread *target, int sig) {
    if (!is_ignored(proc, sig)) {
        return false;
    }
    if (proc->pid == 1) {
        return true;
    }
    for (struct thread *thread = proc->threads; thread;
         thread = thread->proc_next) {
        bool is_target = !target || thread == target;
        if (is_target && !(thread->sig.blocked & SIGBIT(sig))) {
            return true;
        }
    }
    return false;
}

static bool can_take(struct thread *thread, uint64_t sig_bit) {
    return (sig_bit & ~thread->sig.blocked) || (sig_bit & thread->sig.wait_set);
}

// A thread to take a process's signal: one asleep is woken; if one is
// running, it sees the signal on its way out.
static void wake_one_for(struct proc *proc, int sig) {
    uint64_t sig_bit = SIGBIT(sig);
    for (struct thread *thread = proc->threads; thread;
         thread = thread->proc_next) {
        bool is_uninterruptible =
            thread->state == THREAD_BLOCKED && !thread->sleep_queue;
        if (can_take(thread, sig_bit) && !is_uninterruptible) {
            wake_thread(thread);
            return;
        }
    }
    // Else one in an uninterruptible wait looks once that is over
}

static void drop_from_all(struct proc *proc, int sig) {
    drop_signal(proc, get_proc_set(proc), sig);
    for (struct thread *thread = proc->threads; thread;
         thread = thread->proc_next) {
        drop_signal(proc, get_thread_set(thread), sig);
    }
}

// Stops and continues cancel each other, whatever the handlers.
static void handle_stop_or_continue(struct proc *proc, int sig) {
    if (sig == SIGCONT) {
        continue_proc(proc);
        for (int stop = SIGSTOP; stop <= SIGTTOU; stop++) {
            // the four stop signals have numbers in a row
            drop_from_all(proc, stop);
        }
    } else if (is_stop_signal(sig)) {
        drop_signal(proc, get_proc_set(proc), SIGCONT);
    } else if (sig == SIGKILL && proc->stopped) {
        waitq_wakeup_all(&proc->stop_wait); // to die
    }
}

// 1: now pending, 0: merged with one there already, or an error.
static int enqueue_signal(struct proc *proc, struct signal_set set,
                          const struct siginfo *info) {
    // A classic one: later ones merge into the first
    int sig = info->si_signo;
    if (sig < SIGRTMIN) {
        if (*set.pending & SIGBIT(sig)) {
            return 0;
        }
        set.infos[sig] = *info;
        *set.pending |= SIGBIT(sig);
        return 1;
    }

    // A real-time one: each at the end of the queue
    if (proc->sig_queued_count >= SIGQUEUE_MAX) {
        return -EAGAIN;
    }
    struct queued_signal *queued = kmalloc(sizeof(*queued));
    if (!queued) {
        return -EAGAIN;
    }
    *queued = (struct queued_signal){.info = *info};
    struct queued_signal **end = set.queue;
    while (*end) {
        end = &(*end)->next;
    }
    *end = queued;
    proc->sig_queued_count++;
    *set.pending |= SIGBIT(sig);
    return 1;
}

int signal_send_info_locked(struct proc *proc, const struct siginfo *info) {
    int sig = info->si_signo;
    if (proc->state != PROC_ALIVE) {
        return 0;
    }
    handle_stop_or_continue(proc, sig);
    if (is_discarded(proc, nullptr, sig)) {
        return 0;
    }
    int added = enqueue_signal(proc, get_proc_set(proc), info);
    if (added > 0 || sig < SIGRTMIN) {
        wake_one_for(proc, sig);
    }
    return added;
}

int signal_send_thread_locked(struct thread *thread,
                              const struct siginfo *info) {
    struct proc *proc = thread->proc;
    int sig = info->si_signo;
    if (proc->state != PROC_ALIVE) {
        return 0;
    }
    handle_stop_or_continue(proc, sig);
    if (is_discarded(proc, thread, sig)) {
        return 0;
    }
    int added = enqueue_signal(proc, get_thread_set(thread), info);
    if (can_take(thread, SIGBIT(sig))) {
        wake_thread(thread);
    }
    return added;
}

static struct siginfo make_kernel_info(int sig) {
    return (struct siginfo){.si_signo = sig, .si_code = SI_KERNEL};
}

void signal_send_locked(struct proc *proc, int sig) {
    struct siginfo info = make_kernel_info(sig);
    signal_send_info_locked(proc, &info);
}

void signal_send(struct proc *proc, int sig) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    signal_send_locked(proc, sig);
    spin_unlock_irqrestore(&sched_lock, flags);
}

bool signal_send_group_locked(int pgid, int sig) {
    bool found = false;
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->pgid == pgid) {
            signal_send_locked(proc, sig);
            found = true;
        }
    }
    return found;
}

static bool is_queued(struct signal_set set, int sig) {
    for (struct queued_signal *queued = *set.queue; queued;
         queued = queued->next) {
        if (queued->info.si_signo == sig) {
            return true;
        }
    }
    return false;
}

// The oldest of sig off a queue; from the kernel, as it were, if none was kept.
static struct siginfo take_from_queue(struct proc *proc, struct signal_set set,
                                      int sig) {
    struct queued_signal **link = set.queue;
    while (*link && (*link)->info.si_signo != sig) {
        link = &(*link)->next;
    }
    struct queued_signal *queued = *link;
    if (!queued) {
        return make_kernel_info(sig);
    }
    struct siginfo info = queued->info;
    *link = queued->next;
    kfree(queued);
    proc->sig_queued_count--;
    return info;
}

// Takes the next instance of sig off a pending set.
static void dequeue_signal(struct proc *proc, struct signal_set set, int sig,
                           struct siginfo *out) {
    *out = sig < SIGRTMIN ? set.infos[sig] : take_from_queue(proc, set, sig);
    if (sig < SIGRTMIN || !is_queued(set, sig)) {
        *set.pending &= ~SIGBIT(sig);
    }
    if (out->si_code == SI_TIMER) {
        time_take_timer_signal(proc, out);
    }
}

// The thread's own first, as they were meant for it.
static void take_signal(struct thread *thread, int sig, struct siginfo *out) {
    bool is_own = thread->sig.pending & SIGBIT(sig);
    dequeue_signal(thread->proc,
                   is_own ? get_thread_set(thread) : get_proc_set(thread->proc),
                   sig, out);
}

static void drop_signal(struct proc *proc, struct signal_set set, int sig) {
    while (*set.pending & SIGBIT(sig)) {
        struct siginfo unused;
        dequeue_signal(proc, set, sig, &unused);
    }
}

void signal_force(int sig, int code, uintptr_t addr) {
    struct thread *thread = curthread;
    struct proc *proc = thread->proc;
    uint64_t flags = spin_lock_irqsave(&sched_lock);

    // A fault that cannot be handled has to kill rather than loop.
    if ((thread->sig.blocked & SIGBIT(sig)) ||
        proc->sig_actions[sig].handler == SIG_IGN) {
        proc->sig_actions[sig].handler = SIG_DFL;
        thread->sig.blocked &= ~SIGBIT(sig);
    }
    thread->sig.infos[sig] =
        (struct siginfo){.si_signo = sig, .si_code = code, .addr = addr};
    thread->sig.pending |= SIGBIT(sig);

    spin_unlock_irqrestore(&sched_lock, flags);
}

bool signal_is_pending() {
    struct thread *thread = curthread;
    struct proc *proc = thread->proc;
    return proc && (get_deliverable(thread) || proc->exiting || proc->stopped);
}

bool signal_is_killed() {
    struct thread *thread = curthread;
    return thread->proc &&
           ((get_pending(thread) & SIGBIT(SIGKILL)) || thread->proc->exiting);
}

// A syscall that ended with a restartable EINTR: again, or EINTR.
static void finish_syscall(void *frame, bool has_handler,
                           uint64_t action_flags) {
    if (!frame_is_syscall(frame) || curthread->syscall_nr < 0) {
        return;
    }
    bool restarts;
    switch (frame_get_retval(frame)) {
    case -ERESTARTNOINTR:
        restarts = true;
        break;
    case -ERESTARTSYS:
        restarts = !has_handler || (action_flags & SA_RESTART);
        break;
    case -ERESTARTNOHAND:
        restarts = !has_handler;
        break;
    default:
        return;
    }
    if (restarts) {
        frame_restart_syscall(frame, curthread->syscall_nr);
    } else {
        frame_set_retval(frame, -EINTR);
        curthread->sleep_deadline = 0; // the next sleep is a new one
    }
    curthread->syscall_nr = -1;
}

// The default action of the stop signals: every thread of the process.
static void stop_proc(struct proc *proc, int sig) {
    // A terminal's stop signals mean nothing to an orphaned group.
    if (sig != SIGSTOP && is_pgrp_orphaned_locked(proc->pgid)) {
        return;
    }
    proc->stopped = true;
    proc->stop_signal = sig;
    proc->stop_unreported = true;
    proc->continue_unreported = false;
    tell_parent(proc, CLD_STOPPED, sig);
    signal_kick_others_locked(proc);
}

// The mask for while the handler runs; returns the one to put back once it is
// done.
static uint64_t enter_handler_mask(struct thread *thread,
                                   const struct sigaction *action, int sig) {
    // From before sigsuspend, if that is what it interrupts
    struct thread_sig *state = &thread->sig;
    uint64_t old = state->has_saved_mask ? state->saved_mask : state->blocked;
    state->has_saved_mask = false;
    state->blocked |= action->mask & ~UNBLOCKABLE;
    if (!(action->flags & SA_NODEFER)) {
        state->blocked |= SIGBIT(sig);
    }
    return old;
}

void signal_deliver(void *frame) {
    struct thread *thread = curthread;
    struct proc *proc = thread->proc;
    if (!proc) {
        return;
    }

    while (1) {
        uint64_t flags = spin_lock_irqsave(&sched_lock);

        // The process is going
        if (proc->exiting) {
            spin_unlock_irqrestore(&sched_lock, flags);
            proc_thread_exit(0); // another thread ended it all, or exec'd
        }

        // Stopped: sleep until continued
        if (proc->stopped && !(get_pending(thread) & SIGBIT(SIGKILL))) {
            waitq_sleep(&proc->stop_wait); // until SIGCONT, SIGKILL or the end
            spin_unlock_irqrestore(&sched_lock, flags);
            continue;
        }

        // Nothing to deliver: done
        uint64_t deliverable = get_deliverable(thread);
        if (!deliverable) {
            // sigsuspend runs again, from scratch
            if (thread->sig.has_saved_mask) {
                thread->sig.blocked = thread->sig.saved_mask;
                thread->sig.has_saved_mask = false;
            }
            spin_unlock_irqrestore(&sched_lock, flags);
            finish_syscall(frame, false, 0);
            return;
        }

        // Take the lowest one
        int sig = __builtin_ctzll(deliverable) + 1;
        struct siginfo info;
        take_signal(thread, sig, &info);
        struct sigaction action = proc->sig_actions[sig];
        bool is_default = action.handler == SIG_DFL;

        // Ignore it, or stop
        if (action.handler == SIG_IGN ||
            (is_default && is_ignored_by_default(sig))) {
            spin_unlock_irqrestore(&sched_lock, flags);
            continue;
        }
        if (is_default && is_stop_signal(sig)) {
            stop_proc(proc, sig);
            spin_unlock_irqrestore(&sched_lock, flags);
            continue;
        }

        // Any other default action is the end
        if (is_default) {
            spin_unlock_irqrestore(&sched_lock, flags);
            proc_exit(W_SIGNALED(sig));
        }

        // A handler: set the mask while it runs
        uint64_t old_mask = enter_handler_mask(thread, &action, sig);
        if (action.flags & SA_RESETHAND) {
            proc->sig_actions[sig].handler = SIG_DFL;
            proc->sig_actions[sig].flags &= ~(uint64_t)SA_SIGINFO;
        }
        spin_unlock_irqrestore(&sched_lock, flags);

        // Push its frame on the user stack
        finish_syscall(frame, true, action.flags);
        if (signal_frame_push(frame, &action, &info, old_mask,
                              &thread->sig.alt_stack) != 0) {
            proc_exit(W_SIGNALED(SIGSEGV));
        }
        return; // one handler at a time; the rest wait for its sigreturn
    }
}

// A new thread keeps its creator's mask; its alternate stack starts off.
void signal_thread_init(struct thread *thread, struct thread *creator) {
    thread->sig = (struct thread_sig){0};
    thread->sig.blocked = creator ? creator->sig.blocked : 0;
    thread->sig.alt_stack = (struct sigaltstack){.flags = SS_DISABLE};
    waitq_init(&thread->sig_wait);
}

void signal_thread_exit(struct thread *thread) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (thread->sig.queue) {
        struct queued_signal *queued = thread->sig.queue;
        thread->sig.queue = queued->next;
        kfree(queued);
        thread->proc->sig_queued_count--;
    }
    thread->sig.pending = 0;
    spin_unlock_irqrestore(&sched_lock, flags);
}

// The child's one thread is a copy of the caller, altstack and all.
void signal_fork(struct proc *child, struct proc *parent) {
    for (int sig = 1; sig < NSIG; sig++) {
        child->sig_actions[sig] = parent->sig_actions[sig];
    }
    struct thread *thread = child->threads;
    signal_thread_init(thread, curthread);
    thread->sig.alt_stack = curthread->sig.alt_stack;
    child->sig_pending = 0;
}

// Caught signals revert to the default; ignored ones stay ignored.
void signal_exec(struct proc *proc) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (int sig = 1; sig < NSIG; sig++) {
        if (proc->sig_actions[sig].handler != SIG_IGN) {
            proc->sig_actions[sig] = (struct sigaction){0};
        }
    }
    curthread->sig.alt_stack = (struct sigaltstack){.flags = SS_DISABLE};
    spin_unlock_irqrestore(&sched_lock, flags);
}

void signal_exit(struct proc *proc) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (proc->sig_queue) {
        struct queued_signal *queued = proc->sig_queue;
        proc->sig_queue = queued->next;
        kfree(queued);
    }
    proc->sig_queued_count = 0;
    proc->sig_pending = 0;
    spin_unlock_irqrestore(&sched_lock, flags);
}

static bool can_signal(struct proc *sender, struct proc *receiver, int sig) {
    if (sig == SIGCONT && sender->sid == receiver->sid) {
        return true; // a shell's fg, whatever the job has become
    }
    const struct cred *own = &sender->cred, *target = &receiver->cred;
    return own->euid == 0 || own->ruid == target->ruid ||
           own->ruid == target->suid || own->euid == target->ruid ||
           own->euid == target->suid;
}

static struct siginfo make_user_info(int sig, int code) {
    struct proc *self = curproc();
    return (struct siginfo){.si_signo = sig,
                            .si_code = code,
                            .pid = self->pid,
                            .uid = self->cred.ruid};
}

// pid > 0: that process; 0: our group; -1: everyone but init and us; below:
// group -pid.
static bool is_kill_target(struct proc *proc, long pid) {
    if (pid > 0) {
        return proc->pid == pid;
    }
    if (pid == -1) {
        return proc->pid != 1 && proc != curproc();
    }
    return proc->pgid == (pid == 0 ? curproc()->pgid : (int)-pid);
}

long sys_kill(long pid, long sig) {
    if (sig != 0 && !is_valid_signal(sig)) {
        return -EINVAL;
    }
    struct siginfo info = make_user_info(sig, SI_USER);
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    bool found = false;
    bool allowed = false;
    long err = 0;

    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (!is_kill_target(proc, pid) || proc->state != PROC_ALIVE) {
            continue;
        }
        found = true;
        if (!can_signal(curproc(), proc, sig)) {
            continue;
        }
        allowed = true;
        if (sig) {
            long added = signal_send_info_locked(proc, &info);
            err = added < 0 ? added : err;
        }
    }

    spin_unlock_irqrestore(&sched_lock, flags);
    if (!found) {
        return -ESRCH;
    }
    return allowed ? err : -EPERM;
}

// To one thread; tgid -1 is tkill's "whichever process it is in".
long sys_tgkill(long tgid, long tid, long sig) {
    if ((sig != 0 && !is_valid_signal(sig)) || tid <= 0 ||
        (tgid != -1 && tgid <= 0)) {
        return -EINVAL;
    }
    struct siginfo info = make_user_info(sig, SI_TKILL);
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct thread *thread = proc_find_thread_locked(tid);
    long err = 0;
    if (!thread || (tgid != -1 && thread->proc->pid != tgid) ||
        thread->proc->state != PROC_ALIVE) {
        err = -ESRCH;
    } else if (!can_signal(curproc(), thread->proc, sig)) {
        err = -EPERM;
    } else if (sig) {
        err = signal_send_thread_locked(thread, &info);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return err < 0 ? err : 0;
}

long sys_rt_sigqueueinfo(long pid, long sig, const struct siginfo *user_info) {
    // Copy the info in; may it be sent?
    struct siginfo info;
    if (copy_from_user(&info, user_info, sizeof(info)) != 0) {
        return -EFAULT;
    }
    if ((sig != 0 && !is_valid_signal(sig)) || pid <= 0) {
        return -EINVAL;
    }
    struct proc *self = curproc();
    if (info.si_code >= 0 && pid != self->pid) {
        return -EPERM; // SI_USER and kernel codes are not to be forged
    }

    // Fill in our part; send it
    info.si_signo = sig;
    info.pid = self->pid;
    info.uid = self->cred.ruid;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *proc = proc_find_locked(pid);
    long err = 0;
    if (!proc || proc->state != PROC_ALIVE) {
        err = -ESRCH;
    } else if (!can_signal(self, proc, sig)) {
        err = -EPERM;
    } else if (sig) {
        err = signal_send_info_locked(proc, &info);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return err < 0 ? err : 0;
}

long sys_rt_sigaction(long sig, const struct sigaction *user_action,
                      struct sigaction *user_old, long set_size) {
    // Check the signal; read the new action
    if (!is_valid_signal(sig) || set_size != sizeof(uint64_t)) {
        return -EINVAL;
    }
    if (user_action && (sig == SIGKILL || sig == SIGSTOP)) {
        return -EINVAL;
    }
    struct sigaction action;
    if (user_action &&
        copy_from_user(&action, user_action, sizeof(action)) != 0) {
        return -EFAULT;
    }

    // Set it; drop what it now ignores
    struct proc *proc = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct sigaction old_action = proc->sig_actions[sig];
    if (user_action) {
        action.mask &= ~UNBLOCKABLE;
        proc->sig_actions[sig] = action;
        if (is_ignored(proc, sig)) {
            drop_from_all(proc, sig);
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);

    // Copy the old one to the user
    if (user_old &&
        copy_to_user(user_old, &old_action, sizeof(old_action)) != 0) {
        return -EFAULT;
    }
    return 0;
}

long sys_rt_sigprocmask(long how, const uint64_t *user_set, uint64_t *user_old,
                        long set_size) {
    // Read the set from the user
    if (set_size != sizeof(uint64_t)) {
        return -EINVAL;
    }
    uint64_t set = 0;
    if (user_set && copy_from_user(&set, user_set, sizeof(set)) != 0) {
        return -EFAULT;
    }

    // Change the mask
    struct thread *thread = curthread;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    uint64_t old_mask = thread->sig.blocked;
    long err = 0;
    if (user_set) {
        switch (how) {
        case SIG_BLOCK:
            thread->sig.blocked |= set;
            break;
        case SIG_UNBLOCK:
            thread->sig.blocked &= ~set;
            break;
        case SIG_SETMASK:
            thread->sig.blocked = set;
            break;
        default:
            err = -EINVAL;
        }
        thread->sig.blocked &= ~UNBLOCKABLE;

        // What the process has pending and this thread now blocks may be
        // another thread's to take.
        uint64_t moved =
            thread->proc->sig_pending & thread->sig.blocked & ~old_mask;
        for (int sig = 1; moved; sig++, moved >>= 1) {
            if (moved & 1) {
                wake_one_for(thread->proc, sig);
            }
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);

    // Copy the old mask to the user
    if (!err && user_old &&
        copy_to_user(user_old, &old_mask, sizeof(old_mask)) != 0) {
        return -EFAULT;
    }
    return err; // newly unblocked signals go out on the way back to user
}

long sys_rt_sigpending(uint64_t *user_set, long set_size) {
    if (set_size != sizeof(uint64_t)) {
        return -EINVAL;
    }
    struct thread *thread = curthread;
    uint64_t set = get_pending(thread) & thread->sig.blocked;
    return copy_to_user(user_set, &set, sizeof(set));
}

// Sleeps until a signal the mask lets through; its handler returns EINTR.
long sys_rt_sigsuspend(const uint64_t *user_mask, long set_size) {
    // Read the new mask from the user
    uint64_t mask;
    if (set_size != sizeof(uint64_t)) {
        return -EINVAL;
    }
    if (copy_from_user(&mask, user_mask, sizeof(mask)) != 0) {
        return -EFAULT;
    }

    // Swap it in; sleep until a signal
    struct thread *thread = curthread;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    thread->sig.saved_mask = thread->sig.blocked;
    thread->sig.has_saved_mask = true;
    thread->sig.blocked = mask & ~UNBLOCKABLE;
    while (!signal_is_pending()) {
        waitq_sleep_intr(&thread->sig_wait);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return -ERESTARTNOHAND;
}

// pselect and ppoll: a mask for the wait, put back on the way out.
void signal_set_wait_mask(uint64_t mask) {
    struct thread *thread = curthread;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    thread->sig.saved_mask = thread->sig.blocked;
    thread->sig.has_saved_mask = true;
    thread->sig.blocked = mask & ~UNBLOCKABLE;
    spin_unlock_irqrestore(&sched_lock, flags);
}

// Unless a handler is about to run under it, which puts it back itself.
void signal_restore_mask(long result) {
    struct thread *thread = curthread;
    if (result == -ERESTARTNOHAND && signal_is_pending()) {
        return;
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    thread->sig.blocked = thread->sig.saved_mask;
    thread->sig.has_saved_mask = false;
    spin_unlock_irqrestore(&sched_lock, flags);
}

long sys_pause() {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (!signal_is_pending()) {
        waitq_sleep_intr(&curthread->sig_wait);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return -ERESTARTNOHAND;
}

long sys_rt_sigtimedwait(const uint64_t *user_set, struct siginfo *user_info,
                         const void *user_timeout, long set_size) {
    // Read the set and the timeout
    uint64_t set;
    if (set_size != sizeof(set)) {
        return -EINVAL;
    }
    if (copy_from_user(&set, user_set, sizeof(set)) != 0) {
        return -EFAULT;
    }
    uint64_t deadline = 0;
    if (user_timeout) {
        int64_t timeout;
        int err = copy_timespec_in(user_timeout, &timeout);
        if (err) {
            return err;
        }
        deadline = time_get_mono() + (uint64_t)timeout;
    }
    set &= ~UNBLOCKABLE;

    // Take one of them, or sleep until one comes
    struct thread *thread = curthread;
    struct siginfo info;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    long result;
    while (1) {
        uint64_t ready = get_pending(thread) & set;
        if (ready) {
            int sig = __builtin_ctzll(ready) + 1;
            take_signal(thread, sig, &info);
            result = sig;
            break;
        }
        if (signal_is_pending()) {
            result = -EINTR; // another signal's handler comes first
            break;
        }
        thread->sig.wait_set = set;
        int err = user_timeout ? sleep_until(&thread->sig_wait, deadline)
                               : waitq_sleep_intr(&thread->sig_wait);
        thread->sig.wait_set = 0;
        if (err == -ETIMEDOUT) {
            result = -EAGAIN;
            break;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);

    // Tell the user who sent it
    if (result > 0 && user_info &&
        copy_to_user(user_info, &info, sizeof(info)) != 0) {
        return -EFAULT;
    }
    return result;
}

static int check_alt_stack(const struct sigaltstack *stack) {
    if (stack->flags & ~(SS_DISABLE | SS_ONSTACK)) {
        return -EINVAL;
    }
    return (stack->flags & SS_DISABLE) || stack->size >= MINSIGSTKSZ ? 0
                                                                     : -ENOMEM;
}

static void set_alt_stack(struct thread *thread,
                          const struct sigaltstack *stack) {
    if (stack->flags & SS_DISABLE) {
        thread->sig.alt_stack = (struct sigaltstack){.flags = SS_DISABLE};
    } else {
        thread->sig.alt_stack =
            (struct sigaltstack){.sp = stack->sp, .size = stack->size};
    }
}

long sys_sigaltstack(const struct sigaltstack *user_stack,
                     struct sigaltstack *user_old) {
    // On it now?
    struct thread *thread = curthread;
    uintptr_t sp = frame_get_user_sp(thread->frame);
    struct sigaltstack old_stack = thread->sig.alt_stack;
    bool is_in_use = !(old_stack.flags & SS_DISABLE) && sp >= old_stack.sp &&
                     sp - old_stack.sp < old_stack.size;

    // Set a new one, unless we are on the old
    if (user_stack) {
        struct sigaltstack new_stack;
        if (copy_from_user(&new_stack, user_stack, sizeof(new_stack)) != 0) {
            return -EFAULT;
        }
        if (is_in_use) {
            return -EPERM;
        }
        int err = check_alt_stack(&new_stack);
        if (err) {
            return err;
        }
        set_alt_stack(thread, &new_stack);
    }

    // Copy the old one to the user
    if (user_old) {
        old_stack.flags = is_in_use ? SS_ONSTACK : old_stack.flags & SS_DISABLE;
        return copy_to_user(user_old, &old_stack, sizeof(old_stack));
    }
    return 0;
}

long sys_rt_sigreturn() {
    // Pop the frame
    struct thread *thread = curthread;
    uint64_t blocked;
    struct sigaltstack alt_stack;
    long retval;
    thread->syscall_nr = -1; // whatever retval says, this is no restart
    if (signal_frame_pop(thread->frame, &blocked, &alt_stack, &retval) != 0) {
        proc_exit(W_SIGNALED(SIGSEGV));
    }

    // Put back the mask and the alternate stack, which the handler may have
    // changed
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    thread->sig.blocked = blocked & ~UNBLOCKABLE;
    if (check_alt_stack(&alt_stack) == 0) {
        set_alt_stack(thread, &alt_stack);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return retval;
}
