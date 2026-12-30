#include <stdint.h>

#include <cpu.h>
#include <ktime.h>
#include <panic.h>
#include <printf.h>
#include <spinlock.h>

#include "cpufunc.h"
#include "irq.h"

// some seconds: say so, and keep trying
#define STUCK_CYCLES (10ULL * 1000 * 1000 * 1000)

void spin_lock_init(struct spinlock *lock, const char *name) {
    lock->name = name;
    lock->held = 0;
    lock->cpu = -1;
}

static const char *get_name(const struct spinlock *lock) {
    return lock->name ? lock->name : "?";
}

static void print_held_locks(const struct cpu *cpu) {
    for (int i = 0; i < cpu->lock_count && i < MAX_HELD_LOCKS; i++) {
        printf(" %s", cpu->held_locks[i]);
    }
}

static void report_stuck(const struct spinlock *lock) {
    struct cpu *cpu = curcpu();
    int holder = lock->cpu;
    printf("spinlock: cpu %d stuck on %s, held by cpu %d; holding", cpu->id,
           get_name(lock), holder);
    print_held_locks(cpu);
    if (holder >= 0 && holder < MAXCPU) {
        printf("; cpu %d holds", holder);
        print_held_locks(&cpus[holder]);
    }
    printf("\n");
}

static void record_holder(struct spinlock *lock, struct cpu *cpu) {
    lock->cpu = cpu->id;
    if (cpu->lock_count < MAX_HELD_LOCKS) {
        cpu->held_locks[cpu->lock_count] = get_name(lock);
    }
    cpu->lock_count++;
}

// Take the lock's name off the CPU's list; the last one goes into its place.
static void forget_lock(struct cpu *cpu, const struct spinlock *lock) {
    const char *name = get_name(lock);
    int last =
        (cpu->lock_count < MAX_HELD_LOCKS ? cpu->lock_count : MAX_HELD_LOCKS) -
        1;
    for (int i = last; i >= 0; i--) {
        if (cpu->held_locks[i] == name) {
            cpu->held_locks[i] = cpu->held_locks[last];
            break;
        }
    }
    cpu->lock_count--;
}

uint64_t spin_lock_irqsave(struct spinlock *lock) {
    // Turn interrupts off
    uint64_t flags = irq_save();
    struct cpu *cpu = curcpu();

    // Panic if this CPU has it already
    if (lock->held && lock->cpu == cpu->id) {
        panic("spinlock: %s acquired recursively on cpu %d", get_name(lock),
              cpu->id);
    }

    // Take it, or spin until it is free
    if (__atomic_exchange_n(&lock->held, 1, __ATOMIC_ACQUIRE)) {
        uint64_t start = machdep_read_cycles();
        bool reported = false;
        do {
            while (__atomic_load_n(&lock->held, __ATOMIC_RELAXED)) {
                cpu_relax();
                if (!reported && machdep_read_cycles() - start > STUCK_CYCLES) {
                    report_stuck(lock);
                    reported = true;
                }
            }
        } while (__atomic_exchange_n(&lock->held, 1, __ATOMIC_ACQUIRE));
    }

    record_holder(lock, cpu);
    return flags;
}

void spin_unlock(struct spinlock *lock) {
    forget_lock(curcpu(), lock);
    lock->cpu = -1;
    __atomic_store_n(&lock->held, 0, __ATOMIC_RELEASE);
}

void spin_unlock_irqrestore(struct spinlock *lock, uint64_t flags) {
    spin_unlock(lock);
    irq_restore(flags);
}

bool spin_is_held(const struct spinlock *lock) {
    return lock->held && lock->cpu == curcpu()->id;
}
