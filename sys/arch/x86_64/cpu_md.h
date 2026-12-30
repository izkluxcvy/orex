#pragma once

// The per-CPU record and the running thread, by gs, which each CPU points at
// its own.

#define FPU_STATE_SIZE 512 // fxsave's area

// This CPU: only meaningful while it cannot change, with interrupts off.
static inline struct cpu *curcpu() {
    struct cpu *cpu;
    __asm__ __volatile__("mov %0, gs:[16]" : "=r"(cpu));
    return cpu;
}

// One load, so a thread moved between CPUs still finds itself.
static inline struct thread *curthread_load() {
    struct thread *thread;
    __asm__("mov %0, gs:[24]" : "=r"(thread));
    return thread;
}

#define curthread (curthread_load())
