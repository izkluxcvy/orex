#include <cpu.h>
#include <ktime.h>
#include <machdep.h>
#include <printf.h>
#include <sched.h>

#include "apic.h"
#include "cpufunc.h"
#include "ioapic.h"
#include "irq.h"
#include "segment.h"
#include "serial.h"
#include "trap.h"
#include "user.h"

void ps2kbd_init();

static volatile uint64_t ticks;

static void timer_handler(struct trapframe *tf) {
    if (curcpu()->id == 0) {
        ticks++;
    }
    time_tick(tf->cs & 3);
    sched_tick();
}

uint64_t machdep_ticks() { return ticks; }
uint64_t machdep_cycles() { return rdtsc(); }
uint64_t machdep_cycles_hz() { return tsc_hz; }

static bool rdseed_ok, rdrand_ok;

const char *machdep_hwrng_probe(int *bits) {
    rdrand_ok = (cpuid(1).c >> 30) & 1;
    rdseed_ok = cpuid(0).a >= 7 && (cpuid(7).b >> 18) & 1;
    *bits = rdseed_ok ? 64 : 32;
    return rdseed_ok ? "rdseed" : rdrand_ok ? "rdrand" : "none";
}

bool machdep_hwrng(uint64_t *v) {
    for (int i = 0; i < 10; i++) {
        unsigned char ok = 0;
        if (rdseed_ok) {
            __asm__ __volatile__("rdseed %0; setc %1" : "=r"(*v), "=qm"(ok));
        } else if (rdrand_ok) {
            __asm__ __volatile__("rdrand %0; setc %1" : "=r"(*v), "=qm"(ok));
        }
        if (ok) {
            return true;
        }
    }
    return false;
}

void machdep_init() {
    serial_init();
    gdt_init();
    idt_init();
    syscall_init();
    fpu_init();
    printf("machdep: initialized\n");
}

void machdep_init_late() {
    irq_init();
    apic_init();
    irq_register(IRQ_VECTOR_TIMER, timer_handler);
    apic_timer_init(TICK_HZ);
    ioapic_init();
    ps2kbd_init();
    serial_init_late();

    __asm__ __volatile__("sti");
    printf("machdep: interrupts enabled\n");
}
