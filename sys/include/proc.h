#pragma once

#include <stddef.h>
#include <stdint.h>

#include <cred.h>
#include <ktime.h>
#include <resource.h>
#include <signal.h>
#include <spinlock.h>
#include <vfs.h>
#include <waitq.h>

struct exec_args;
struct file;
struct ktimer;
struct queued_signal;
struct thread;
struct tty;
struct vmspace;

typedef int pid_t;

#define PROC_NAME_MAX 16
#define PROC_FD_MAX   256
#define PROC_CMD_MAX  256

#define WNOHANG    1
#define WUNTRACED  2
#define WEXITED    4
#define WCONTINUED 8
#define WNOWAIT    0x0100'0000

// Wait status encoding, as <sys/wait.h> decodes it.
#define W_EXITCODE(code)       (((code) & 0xff) << 8)
#define W_SIGNALED(sig)        ((sig) & 0x7f)
#define W_STOPPED(sig)         (((sig) << 8) | 0x7f)
#define W_CONTINUED            0xffff
#define W_GET_SIGNAL(status)   ((status) & 0x7f) // 0 if it called exit
#define W_GET_EXITCODE(status) (((status) >> 8) & 0xff)

// clone's flags.
#define CLONE_VM             0x00000100
#define CLONE_FS             0x00000200
#define CLONE_FILES          0x00000400
#define CLONE_SIGHAND        0x00000800
#define CLONE_VFORK          0x00004000
#define CLONE_THREAD         0x00010000
#define CLONE_SYSVSEM        0x00040000
#define CLONE_SETTLS         0x00080000
#define CLONE_PARENT_SETTID  0x00100000
#define CLONE_CHILD_CLEARTID 0x00200000
#define CLONE_DETACHED       0x00400000
#define CLONE_CHILD_SETTID   0x0100'0000

#define EXIT_GROUP 1
#define EXIT_EXEC  2

enum proc_state {
    PROC_ALIVE,
    PROC_ZOMBIE, // exited, waiting for the parent to collect the status
};

struct proc {
    pid_t pid;
    pid_t pgid;
    pid_t sid;
    struct tty *ctty; // the controlling terminal, or null
    bool execed;      // setpgid may no longer move it
    char name[PROC_NAME_MAX];
    // argv, each string ending in NUL, cut short to fit
    char cmdline[PROC_CMD_MAX];
    size_t cmdline_len;
    int64_t start_time; // seconds since the epoch
    enum proc_state state;
    int status;

    struct vmspace *vm;     // null for proc0
    struct thread *threads; // linked by proc_next
    int thread_count;
    int exiting;                // EXIT_GROUP or EXIT_EXEC: the rest go
    int exit_status;            // what EXIT_GROUP left
    struct waitq exec_wait;     // exec, until it is the only thread
    struct spinlock files_lock; // fds, fd_flags and cwd
    struct file *fds[PROC_FD_MAX];
    uint8_t fd_flags[PROC_FD_MAX]; // FD_CLOEXEC
    struct vnode *cwd;             // null: the root
    struct cred cred;
    uint32_t umask;
    int nice;
    struct rlimit64 limits[RLIM_NLIMITS];

    struct proc *parent;
    struct proc *children;
    struct proc *sibling;
    struct waitq child_exit; // this process waiting on its children
    struct proc *all_next;   // proc_list

    // Sent to the process as a whole; each thread has its own as well.
    uint64_t sig_pending;
    struct k_sigaction sig_actions[NSIG];
    struct siginfo sig_infos[SIGRTMIN]; // the first sender of each
    struct queued_signal *sig_queue;    // real-time: every sender
    int sig_queued_count;               // with the threads' own
    bool stopped;
    int stop_signal;
    bool stop_unreported, continue_unreported; // news for wait
    struct waitq stop_wait;
    const struct proc *lock_blocker; // whose record lock it waits for

    struct cputime cputime;
    uint64_t child_user_ns, child_system_ns; // ns, of waited-for children
    uint64_t cpu_ns;                         // the thread's, once it is gone
    struct ktimer *itimer_real;              // alarm and ITIMER_REAL
    uint64_t itimer_left[3], itimer_interval[3]; // VIRTUAL, PROF
    struct ktimer *timers[TIMER_MAX];
};

// Parent of processes started by kernel threads.
extern struct proc proc0;

// Every started process, under sched_lock.
extern struct proc *proc_list;

struct proc *curproc();

struct proc *proc_spawn(const char *path, const char *const *argv,
                        const char *const *envp);
int proc_exec(const char *path, struct vnode *given,
              const struct exec_args *args);
pid_t proc_fork();
long proc_clone_thread(unsigned long flags, uintptr_t sp, int *user_parent_tid,
                       int *user_child_tid, uintptr_t tls);
[[noreturn]] void proc_exit(int status);        // every thread, as exit_group
[[noreturn]] void proc_thread_exit(int status); // this one; the last, all
struct thread *proc_find_thread_locked(pid_t tid);
pid_t proc_wait(pid_t pid, int *status, int options, struct siginfo *info,
                void *rusage);

struct proc *proc_find_locked(pid_t pid); // sched_lock held
int proc_setpgid(pid_t pid, pid_t pgid);
pid_t proc_setsid();
pid_t proc_getsid(pid_t pid);
bool is_pgrp_orphaned_locked(pid_t pgid); // sched_lock held
pid_t proc_getpgid(pid_t pid);

long sys_clone(unsigned long flags, uintptr_t sp, int *user_parent_tid,
               int *user_child_tid, uintptr_t tls);
long sys_wait4(long pid, int *user_status, long options, void *user_rusage);
long sys_waitid(long idtype, long id, struct siginfo *user_info, long options,
                void *user_rusage);
long sys_getpid();
long sys_getppid();
long sys_gettid();
long sys_set_tid_address(int *user_child_tid);
[[noreturn]] void sys_exit(long code);       // this thread
[[noreturn]] void sys_exit_group(long code); // every thread
