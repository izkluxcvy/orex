#pragma once

#include <stdint.h>

struct proc;
struct queued_signal;
struct thread;

// Linux numbering: the classic 1-31, then real-time 32-64.
#define NSIG     65
#define SIGRTMIN 32

#define SIGHUP    1
#define SIGINT    2
#define SIGQUIT   3
#define SIGILL    4
#define SIGTRAP   5
#define SIGABRT   6
#define SIGBUS    7
#define SIGFPE    8
#define SIGKILL   9
#define SIGUSR1   10
#define SIGSEGV   11
#define SIGUSR2   12
#define SIGPIPE   13
#define SIGALRM   14
#define SIGTERM   15
#define SIGSTKFLT 16
#define SIGCHLD   17
#define SIGCONT   18
#define SIGSTOP   19
#define SIGTSTP   20
#define SIGTTIN   21
#define SIGTTOU   22
#define SIGURG    23
#define SIGXCPU   24
#define SIGXFSZ   25
#define SIGVTALRM 26
#define SIGPROF   27
#define SIGWINCH  28
#define SIGIO     29
#define SIGPWR    30
#define SIGSYS    31

#define SIG_DFL 0
#define SIG_IGN 1

#define SA_NOCLDSTOP 0x00000001
#define SA_NOCLDWAIT 0x00000002
#define SA_SIGINFO   0x00000004
#define SA_RESTORER  0x04000000
#define SA_ONSTACK   0x08000000
#define SA_RESTART   0x10000000
#define SA_NODEFER   0x40000000
#define SA_RESETHAND 0x80000000

#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

#define SS_ONSTACK   1
#define SS_DISABLE   2
#define MINSIGSTKSZ  2048
#define SIGQUEUE_MAX 256 // queued real-time signals per process

#define SIGBIT(sig) (1ULL << ((sig) - 1))

// si_code values.
#define SI_USER       0
#define SI_KERNEL     0x80
#define SI_QUEUE      (-1)
#define SI_TKILL      (-6)
#define SI_TIMER      (-2)
#define SEGV_MAPERR   1
#define SEGV_ACCERR   2
#define BUS_ADRERR    2
#define ILL_ILLOPN    2
#define FPE_INTDIV    1
#define FPE_FLTINV    7
#define TRAP_BRKPT    1
#define CLD_EXITED    1
#define CLD_KILLED    2
#define CLD_STOPPED   5
#define CLD_CONTINUED 6

struct sigaction {
    uintptr_t handler;
    uint64_t flags;
    uintptr_t restorer;
    uint64_t mask;
};

// Linux's siginfo_t, 128 bytes.
struct siginfo {
    int32_t si_signo, si_errno, si_code, pad;
    union {
        struct {
            int32_t pid;
            uint32_t uid;
            union {
                int32_t status; // SIGCHLD
                uint64_t value; // sigqueue
            };
        };
        uintptr_t addr; // faults
        uint8_t bytes[112];
    };
};

static_assert(sizeof(struct siginfo) == 128);

// sigaltstack's stack_t.
struct sigaltstack {
    uintptr_t sp;
    int32_t flags;
    uint32_t pad;
    uint64_t size;
};

// A thread's own: its mask, what was sent to it alone, its alternate stack.
// Handlers and what was sent to the whole process live in struct proc.
struct thread_sig {
    uint64_t pending;
    uint64_t blocked;
    uint64_t saved_mask; // sigsuspend's mask to put back
    bool has_saved_mask; // whether saved_mask is set
    uint64_t wait_set;   // sigtimedwait's: these wake it too
    struct sigaltstack alt_stack;
    struct siginfo infos[SIGRTMIN]; // the first sender of each
    struct queued_signal *queue;    // real-time: every sender
};

// The restartable EINTRs, which never reach user mode.
#define ERESTARTSYS    512 // restart unless a handler without SA_RESTART runs
#define ERESTARTNOINTR 513 // always restart
#define ERESTARTNOHAND 514 // restart only if no handler runs

// From the kernel itself (SI_KERNEL); _info forms carry who and why.
// A process's signals go to whichever of its threads takes them.
void signal_send(struct proc *proc, int sig);
void signal_send_locked(struct proc *proc, int sig); // sched_lock held
int signal_send_info_locked(struct proc *proc, const struct siginfo *info);
int signal_send_thread_locked(struct thread *thread,
                              const struct siginfo *info);
bool signal_send_group_locked(int pgid, int sig); // sched_lock held

// For a fault: taken even if blocked or ignored.
void signal_force(int sig, int code, uintptr_t addr);

// A signal to act on, or the process stopping, exiting or exec'ing.
bool signal_is_pending();
bool signal_is_killed(); // SIGKILL on its way, or the process ending
void signal_set_wait_mask(uint64_t mask);
void signal_restore_mask(long result);
void signal_deliver(void *frame); // on the way back to user mode

// or null
void signal_thread_init(struct thread *thread, struct thread *creator);
void signal_thread_exit(struct thread *thread);
void signal_fork(struct proc *child, struct proc *parent);
void signal_exec(struct proc *proc);
void signal_exit(struct proc *proc); // drops what is still queued
// sched_lock held
bool signal_is_ignored_or_blocked(struct proc *proc, int sig);
void signal_kick_others_locked(struct proc *proc); // into signal_deliver

long sys_kill(long pid, long sig);
long sys_rt_sigaction(long sig, const struct sigaction *user_action,
                      struct sigaction *user_old, long set_size);
long sys_rt_sigprocmask(long how, const uint64_t *user_set, uint64_t *user_old,
                        long set_size);
long sys_rt_sigreturn();
long sys_rt_sigpending(uint64_t *user_set, long set_size);
long sys_rt_sigsuspend(const uint64_t *user_mask, long set_size);
long sys_rt_sigtimedwait(const uint64_t *user_set, struct siginfo *user_info,
                         const void *user_timeout, long set_size);
long sys_rt_sigqueueinfo(long pid, long sig, const struct siginfo *user_info);
long sys_sigaltstack(const struct sigaltstack *user_stack,
                     struct sigaltstack *user_old);
long sys_tgkill(long tgid, long tid, long sig);
long sys_pause();
