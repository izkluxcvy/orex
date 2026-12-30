#pragma once

#include <stdint.h>

#include <waitq.h>

struct thread;

// The owner and a waiters bit in one word: uncontended, one atomic each way.
struct mutex {
    uintptr_t word; // owner | MUTEX_WAITERS; 0 when free
    struct waitq waiters;
    struct mutex *held_next; // in owner's held list, once there are waiters
    bool listed;
};

#define MUTEX_WAITERS 1UL

struct cond {
    struct waitq waiters;
};

void mutex_init(struct mutex *mutex);
void mutex_lock(struct mutex *mutex);
bool mutex_trylock(struct mutex *mutex); // whether it was free, and is ours now
void mutex_unlock(struct mutex *mutex);

void mutex_update_priority(struct thread *thread);

void cond_init(struct cond *cond);
void cond_wait(struct cond *cond, struct mutex *mutex);
void cond_signal(struct cond *cond);
void cond_broadcast(struct cond *cond);
