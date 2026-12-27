#pragma once

#define FPU_STATE_SIZE 512 // fxsave area

static inline struct cpu *curcpu() {
    struct cpu *c;
    __asm__ __volatile__("mov %0, gs:[16]" : "=r"(c));
    return c;
}

static inline struct thread *curthread_load() {
    struct thread *t;
    __asm__ __volatile__("mov %0, gs:[24]" : "=r"(t));
    return t;
}

#define curthread (curthread_load())
