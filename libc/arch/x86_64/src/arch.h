#pragma once

#include <stdint.h>

#include <syscall.h>

#define ARCH_SET_FS 0x1002

// fs:0 holds the thread pointer itself, which points at struct pthread
static inline uintptr_t __get_tp() {
    uintptr_t tp;
    __asm__("mov %0, fs:0" : "=r"(tp));
    return tp;
}

static inline long __set_tp(uintptr_t tp) {
    return __syscall2(SYS_arch_prctl, ARCH_SET_FS, (long)tp);
}

#define TP_FROM_SELF(self) ((uintptr_t)(self))
#define SELF_FROM_TP(tp)   ((struct pthread *)(tp))

// Program counter in a signal's ucontext_t
#define UC_PC(uc) ((uc)->uc_mcontext.gregs[REG_RIP])

static inline void __spin_pause() { __builtin_ia32_pause(); }

static inline uint64_t __cycles() {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
