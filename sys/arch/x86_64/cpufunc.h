#pragma once

#include <stdint.h>

struct cpuid {
    uint32_t eax, ebx, ecx, edx;
};

static inline struct cpuid cpuid(uint32_t leaf) {
    struct cpuid regs;
    __asm__ __volatile__("cpuid"
                         : "=a"(regs.eax), "=b"(regs.ebx), "=c"(regs.ecx),
                           "=d"(regs.edx)
                         : "a"(leaf), "c"(0));
    return regs;
}

static inline uint64_t rdtsc() {
    uint32_t low, high;
    __asm__ __volatile__("rdtsc" : "=a"(low), "=d"(high));
    return ((uint64_t)high << 32) | low;
}

#define ELF_MACHINE  62       // EM_X86_64: what exec takes
#define MACHINE_NAME "x86_64" // uname -m

// AT_HWCAP's word for programs: CPUID's feature bits, as Linux gives them.
static inline uint64_t cpu_hwcap() { return cpuid(1).edx; }

static inline void cpu_relax() { __asm__ __volatile__("pause"); }

// Interrupts off on entry: asleep until one comes, which is then taken (sti's
// one-instruction shadow keeps the two from racing).
static inline void cpu_idle() { __asm__ __volatile__("sti\n\thlt"); }

// Stopped, interrupts off; a wakeup only brings it here again.
static inline void cpu_halt() { __asm__ __volatile__("cli\n\thlt"); }
