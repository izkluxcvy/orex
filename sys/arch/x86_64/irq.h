#pragma once

#include <stdint.h>

#include "trap.h"

#define IRQ_VECTOR_BASE  0x20
#define IRQ_VECTOR_TIMER 0x20
#define IRQ_VECTOR_ISA   0x30 // ISA IRQ n arrives as 0x30 + n
// and PCI devices' message interrupts from here
#define IRQ_VECTOR_MSI      0x40
#define IRQ_VECTOR_SPURIOUS 0xff

static inline uint64_t irq_save() {
    uint64_t flags;
    __asm__ __volatile__("pushfq\n\t"
                         "pop %0\n\t"
                         "cli"
                         : "=r"(flags)::"memory");
    return flags;
}

static inline void irq_enable() { __asm__ __volatile__("sti" ::: "memory"); }

static inline void irq_restore(uint64_t flags) {
    __asm__ __volatile__("push %0\n\t"
                         "popfq" ::"r"(flags)
                         : "memory", "cc");
}

typedef void (*irq_handler_t)(struct trapframe *frame);

void irq_init();
void irq_register(uint8_t vector, irq_handler_t handler);
uint8_t irq_alloc_vector();
void irq_dispatch(struct trapframe *frame);
