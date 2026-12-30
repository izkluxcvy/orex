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

static void timer_handle_irq(struct trapframe *frame) {
    if (curcpu()->id == 0) {
        ticks++;
    }
    time_handle_tick(frame->cs & 3);
    sched_handle_tick();
}

uint64_t machdep_get_ticks() { return ticks; }
uint64_t machdep_read_cycles() { return rdtsc(); }
uint64_t machdep_get_cycles_hz() { return tsc_hz; }

static bool has_rdseed, has_rdrand;

// RDSEED's words are entropy; RDRAND's come from a DRBG, credited at half.
const char *machdep_find_random_source(int *bits_per_word) {
    has_rdrand = cpuid(1).ecx >> 30 & 1;
    has_rdseed = cpuid(0).eax >= 7 && (cpuid(7).ebx >> 18 & 1);
    if (has_rdseed) {
        *bits_per_word = 64;
        return "rdseed";
    }
    if (has_rdrand) {
        *bits_per_word = 32;
        return "rdrand";
    }
    *bits_per_word = 0;
    return "none";
}

bool machdep_read_random(uint64_t *word) {
    // it may be out of numbers for a moment
    for (int tries = 0; tries < 10; tries++) {
        bool is_valid = false;
        if (has_rdseed) {
            __asm__ __volatile__("rdseed %0; setc %1"
                                 : "=r"(*word), "=qm"(is_valid));
        } else if (has_rdrand) {
            __asm__ __volatile__("rdrand %0; setc %1"
                                 : "=r"(*word), "=qm"(is_valid));
        }
        if (is_valid) {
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
    irq_register(IRQ_VECTOR_TIMER, timer_handle_irq);
    apic_init_timer(TICK_HZ);
    ioapic_init();
    ps2kbd_init();
    serial_init_late();

    irq_enable();
    printf("machdep: interrupts enabled\n");
}
