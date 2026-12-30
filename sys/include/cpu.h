#pragma once

#include <stddef.h>
#include <stdint.h>

struct thread;

#define MAXCPU         32
#define MAX_HELD_LOCKS 8 // names kept of the spinlocks a CPU holds

struct cpu {
    uint64_t kernel_rsp;   // top of the running thread's kernel stack
    uint64_t user_rsp;     // scratch for the syscall entry
    struct cpu *self;      // gs:16, what curcpu() reads
    struct thread *thread; // gs:24, running thread, null before sched_init()
    int id;
    uint32_t apic_id;
    struct thread *idle; // this CPU's idle thread
    // set by the timer or another CPU, acted on at trap exit
    volatile bool need_resched;
    int lock_count; // spinlocks held, for the diagnostics
    const char *held_locks[MAX_HELD_LOCKS]; // their names
};

static_assert(offsetof(struct cpu, kernel_rsp) == 0);
static_assert(offsetof(struct cpu, user_rsp) == 8);
static_assert(offsetof(struct cpu, self) == 16);
static_assert(offsetof(struct cpu, thread) == 24);

extern struct cpu cpus[MAXCPU];
extern int cpu_count; // those running

#include "cpu_md.h" // curcpu() and curthread, as the machine keeps them
