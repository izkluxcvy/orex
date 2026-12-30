#include <stdint.h>

#include <printf.h>
#include <random.h>
#include <sched.h>

#include "apic.h"
#include "irq.h"
#include "trap.h"

#define IRQ_COUNT (TRAP_VECTORS - IRQ_VECTOR_BASE)

static irq_handler_t handlers[IRQ_COUNT];

void irq_init() {
    for (unsigned i = 0; i < IRQ_COUNT; i++) {
        handlers[i] = nullptr;
    }
}

void irq_register(uint8_t vector, irq_handler_t handler) {
    if (vector < IRQ_VECTOR_BASE) {
        return;
    }
    handlers[vector - IRQ_VECTOR_BASE] = handler;
}

// A vector no one has: for MSI, from above the ISA ones; 0 when they are gone.
uint8_t irq_alloc_vector() {
    static unsigned next_vector = IRQ_VECTOR_MSI;
    return next_vector < IRQ_VECTOR_SPURIOUS ? next_vector++ : 0;
}

void irq_dispatch(struct trapframe *frame) {
    uint8_t vector = frame->vector;

    // Spurious: nothing to do
    if (vector == IRQ_VECTOR_SPURIOUS) {
        return;
    }

    // Call its handler
    irq_handler_t handler = handlers[vector - IRQ_VECTOR_BASE];
    if (handler) {
        handler(frame);
    } else {
        printf("irq: unhandled vector 0x%lx\n", (unsigned long)vector);
    }

    // Send EOI
    apic_send_eoi();
    random_add_interrupt(vector);

    // Let another thread run?
    sched_preempt();
}
