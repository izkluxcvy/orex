#pragma once

#include <stddef.h>
#include <stdint.h>

struct proc;
struct thread;
struct waitq;

#define TICK_HZ 1000
#define TICK_NS (1'000'000'000 / TICK_HZ)
#define NSEC    1'000'000'000LL

#define CLOCK_REALTIME           0
#define CLOCK_MONOTONIC          1
#define CLOCK_PROCESS_CPUTIME_ID 2
#define CLOCK_THREAD_CPUTIME_ID  3
#define CLOCK_MONOTONIC_RAW      4
#define CLOCK_REALTIME_COARSE    5
#define CLOCK_MONOTONIC_COARSE   6
#define CLOCK_BOOTTIME           7

#define TIMER_ABSTIME 1
#define TIMER_MAX     32 // POSIX timers per process

// The time a process or a thread has had, in user mode and in the kernel.
struct cputime {
    uint64_t user_ticks, system_ticks; // timer ticks that found it there
    uint64_t user_ns, system_ns;       // in ns, as last told
};

uint64_t machdep_read_cycles();
uint64_t machdep_get_cycles_hz();
uint64_t rtc_read(); // seconds since the epoch

void time_init();
void time_handle_tick(bool user); // from the timer interrupt
uint64_t time_get_mono();         // ns since boot
int64_t time_get_real();          // ns since the epoch

// With sched_lock held: sleeps on wait_queue (or nothing) until woken, a
// signal, or the monotonic deadline; 0, -EINTR or -ETIMEDOUT.
int sleep_until(struct waitq *wait_queue, uint64_t deadline);

// The scheduler's bookkeeping of CPU time.
void time_count_switch(struct thread *prev, struct thread *next);
uint64_t time_get_thread_cpu(struct thread *thread); // ns run
// sched_lock held: its threads'
uint64_t time_get_proc_cpu(const struct proc *proc);

void time_init_child(struct proc *child);
void time_drop_timers(struct proc *proc);
void time_drop_all_timers(struct proc *proc);
void time_add_child_times(struct proc *parent, struct proc *child);

// Linux's, as the user has them.
struct timespec {
    int64_t sec, nsec;
};

struct timeval {
    int64_t sec, usec;
};

int64_t timespec_to_ns(struct timespec ts); // no further than INT64_MAX
// EINVAL if not a time
int copy_timespec_in(const struct timespec *user_ts, int64_t *ns);

long sys_clock_gettime(long clock, struct timespec *user_ts);
long sys_clock_settime(long clock, const struct timespec *user_ts);
long sys_clock_getres(long clock, struct timespec *user_ts);
long sys_nanosleep(const struct timespec *user_request,
                   struct timespec *user_remaining);
long sys_clock_nanosleep(long clock, long flags,
                         const struct timespec *user_request,
                         struct timespec *user_remaining);
long sys_setitimer(long which, const void *user_new, void *user_old);
long sys_getitimer(long which, void *user_current);
long sys_timer_create(long clock, const void *user_event, int *user_id);
long sys_timer_settime(long id, long flags, const void *user_new,
                       void *user_old);
long sys_timer_gettime(long id, void *user_current);
long sys_timer_getoverrun(long id);
long sys_timer_delete(long id);
long sys_times(void *user_times);
long sys_getrusage(long who, void *user_rusage);
void time_fill_rusage(struct proc *proc, void *out); // a struct rusage

struct siginfo;
void time_take_timer_signal(struct proc *proc, struct siginfo *info);
