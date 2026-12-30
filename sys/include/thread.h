#pragma once

#include <stddef.h>
#include <stdint.h>

#include <cpu.h>
#include <ktime.h>
#include <sched.h>
#include <signal.h>
#include <waitq.h>

#define THREAD_NAME_MAX   16
#define THREAD_STACK_SIZE (16 * 1024)
// files a syscall holds on to, as fd_get gives them
#define MAX_BORROWED_FILES 8

struct file;
struct mutex;
struct pmap;
struct proc;

typedef int tid_t;

typedef void *(*thread_entry_t)(void *);

enum thread_state {
    THREAD_READY,   // on a run queue, waiting for a CPU
    THREAD_RUNNING, // currently on the CPU
    THREAD_BLOCKED, // waiting on something; not on any run queue
    THREAD_ZOMBIE,  // finished, waiting to be reaped
};

struct thread {
    uint64_t rsp;

    tid_t tid;
    char name[THREAD_NAME_MAX];

    enum thread_state state;
    uintptr_t wchan; // where it last went to sleep: its caller's return address
    int policy;
    int priority;      // effective, may be inherited
    int base_priority; // as set by sched_setscheduler
    uint32_t slice;    // ticks left in the current quantum

    thread_entry_t entry;
    void *arg;
    void *retval;

    void *stack; // kernel stack
    size_t stack_size;

    struct mutex *blocked_on;   // mutex being waited for, for PI chains
    struct mutex *held_mutexes; // mutexes owned, linked by held_next

    struct proc *proc;        // null for kernel threads
    struct thread *proc_next; // the process's other threads
    tid_t user_tid;           // gettid's, from the pid space
    struct thread_sig sig;
    struct waitq sig_wait; // sigsuspend, pause and sigtimedwait
    struct file *borrowed[MAX_BORROWED_FILES];
    int borrowed_count;
    bool uaccess_kernel;     // "user" pointers may be the kernel's
    struct pmap *pmap;       // address space; null means the kernel's
    void *frame;             // trapframe of the syscall in progress
    long syscall_nr;         // for restarting it; -1 once it may not
    uint64_t cpu_ns;         // run so far, not counting now
    uint64_t run_start;      // when it last got the CPU
    bool timed_out;          // sleep_until's deadline passed
    uint64_t sleep_deadline; // nanosleep's, kept for when it is run again
    struct cputime cputime;
    uintptr_t tls;         // user FS base
    uintptr_t clear_tid;   // zeroed and woken as a futex at exit
    uintptr_t robust_list; // set_robust_list's head, walked at exit
    // the FPU's registers, for user threads only
    alignas(16) uint8_t fpu[FPU_STATE_SIZE];

    bool detached;
    struct waitq joiners;
    struct waitq *sleep_queue; // set while in an interruptible sleep

    struct thread *next, *prev; // run queue / wait queue links
};

struct thread *thread_alloc(const char *name, thread_entry_t entry, void *arg,
                            int policy, int priority);
struct thread *thread_create(const char *name, thread_entry_t entry, void *arg,
                             int policy, int priority);
[[noreturn]] void thread_exit(void *retval);
[[noreturn]] void thread_exit_locked(void *retval); // sched_lock held
int thread_join(struct thread *thread, void **retval);
int thread_detach(struct thread *thread);
void thread_yield();
void thread_reap();
void thread_free(struct thread *thread); // never started

static inline struct thread *thread_self() { return curthread; }
