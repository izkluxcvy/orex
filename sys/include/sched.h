#pragma once

#include <stdint.h>

// POSIX scheduling policies
#define SCHED_OTHER 0
#define SCHED_FIFO  1
#define SCHED_RR    2

#define SCHED_PRIO_MIN    0
#define SCHED_PRIO_MAX    99
#define SCHED_PRIO_LEVELS (SCHED_PRIO_MAX + 1)

#define SCHED_QUANTUM 10

struct spinlock;
struct thread;

int sched_get_priority_min(int policy);
int sched_get_priority_max(int policy);
int sched_setscheduler(struct thread *thread, int policy, int priority);
// sched_lock held
int sched_setscheduler_locked(struct thread *thread, int policy, int priority);

extern struct spinlock sched_lock;

void sched_init();
void sched_enqueue(struct thread *thread);
void sched_set_priority(struct thread *thread, int priority);
void schedule();

void sched_unlock_new_thread();

void sched_handle_tick();
void sched_preempt();

struct k_sched_param;
struct k_timespec;
long sys_sched_setscheduler(long tid, long policy,
                            const struct k_sched_param *user_param, bool keep);
// 0: policy, 1: param
long sys_sched_get(long tid, struct k_sched_param *user_param, int which);
long sys_sched_get_priority_max(long policy);
long sys_sched_get_priority_min(long policy);
long sys_sched_rr_get_interval(long tid, struct k_timespec *user_ts);
long sys_sched_affinity(long tid, unsigned long len, uint64_t *user_mask,
                        bool set);
long sys_priority(long which, long who, long nice, bool set);
long sys_sched_yield();
