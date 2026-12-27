#pragma once

#include <stdint.h>

struct cpuid {
    uint32_t a, b, c, d;
};

static inline struct cpuid cpuid(uint32_t leaf) {
    struct cpuid r;
    __asm__ __volatile__("cpuid"
                         : "=a"(r.a), "=b"(r.b), "=c"(r.c), "=d"(r.d)
                         : "a"(leaf), "c"(0));
    return r;
}

static inline uint64_t rdtsc() {
    uint32_t lo, hi;
    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

#define ELF_MACHINE  EM_X86_64
#define MACHINE_NAME "x86_64"

static inline uint64_t cpu_hwcap() { return cpuid(1).d; }

static inline void cpu_relax() { __asm__ __volatile__("pause"); }

// Called with interrupts off, returns with them on
static inline void cpu_idle() { __asm__ __volatile__("sti\n\thlt"); }

static inline void cpu_halt() { __asm__ __volatile__("cli\n\thlt"); }
