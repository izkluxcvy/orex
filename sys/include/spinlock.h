#pragma once

#include <stdint.h>

struct spinlock {
    const char *name;
    volatile int held; // the lock word: 1 while taken
    int cpu;           // whose, while held
};

void spin_lock_init(struct spinlock *lock, const char *name);

uint64_t spin_lock_irqsave(struct spinlock *lock);
void spin_unlock_irqrestore(struct spinlock *lock, uint64_t flags);

void spin_unlock(struct spinlock *lock);

bool spin_is_held(const struct spinlock *lock); // by this CPU
