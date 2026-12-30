#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <panic.h>
#include <printf.h>
#include <proc.h>
#include <signal.h>
#include <syscall.h>
#include <thread.h>
#include <uaccess.h>
#include <vm.h>

#include "irq.h"
#include "pmap.h"
#include "segment.h"
#include "trap.h"

struct interrupt_descriptor {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

#define GATE_INTERRUPT 0x8e // present, ring 0, 64-bit interrupt gate
#define GATE_USER      0x60 // DPL 3: an int instruction may reach it

static struct interrupt_descriptor idt[TRAP_VECTORS];

static const char *const exception_names[EXCEPTION_COUNT] = {
    "Divide Error",
    "Debug",
    "NMI Interrupt",
    "Breakpoint",
    "Overflow",
    "BOUND Range Exceeded",
    "Invalid Opcode",
    "Device Not Available",
    "Double Fault",
    "Coprocessor Segment Overrun",
    "Invalid TSS",
    "Segment Not Present",
    "Stack-Segment Fault",
    "General Protection Fault",
    "Page Fault",
    "Reserved",
    "x87 FPU Error",
    "Alignment Check",
    "Machine Check",
    "SIMD Floating-Point Exception",
    "Virtualization Exception",
    "Control Protection Exception",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Hypervisor Injection Exception",
    "VMM Communication Exception",
    "Security Exception",
    "Reserved",
};

// The address a page fault was for.
static uintptr_t read_fault_address() {
    uintptr_t cr2;
    __asm__ __volatile__("mov %0, cr2" : "=r"(cr2));
    return cr2;
}

static void print_frame(struct trapframe *frame) {
    printf("\n*** CPU exception: %s", exception_names[frame->vector]);
    printf(" (vector %lx, error %lx)\n", frame->vector, frame->error_code);
    printf("rip=%lx cs=%lx rflags=%lx\n", frame->rip, frame->cs, frame->rflags);
    printf("rsp=%lx ss=%lx\n", frame->rsp, frame->ss);
    printf("rax=%lx rbx=%lx rcx=%lx rdx=%lx\n", frame->rax, frame->rbx,
           frame->rcx, frame->rdx);
    printf("rsi=%lx rdi=%lx rbp=%lx\n", frame->rsi, frame->rdi, frame->rbp);
    printf("r8=%lx r9=%lx r10=%lx r11=%lx\n", frame->r8, frame->r9, frame->r10,
           frame->r11);
    printf("r12=%lx r13=%lx r14=%lx r15=%lx\n", frame->r12, frame->r13,
           frame->r14, frame->r15);

    if (frame->vector == VECTOR_PAGE_FAULT) {
        printf("cr2=%lx\n", read_fault_address());
    }
}

[[noreturn]] static void panic_on_exception(struct trapframe *frame) {
    print_frame(frame);
    panic("trap: unhandled CPU exception");
}

// The signal and si_code for a fault; si_addr is the instruction.
static void send_fault_signal(struct trapframe *frame) {
    switch (frame->vector) {
    case VECTOR_DIVIDE_ERROR:
        signal_force(SIGFPE, FPE_INTDIV, frame->rip);
        break;
    case VECTOR_X87:
    case VECTOR_SIMD:
        signal_force(SIGFPE, FPE_FLTINV, frame->rip);
        break;
    case VECTOR_BREAKPOINT:
        signal_force(SIGTRAP, TRAP_BRKPT, frame->rip);
        break;
    case VECTOR_INVALID_OPCODE:
        signal_force(SIGILL, ILL_ILLOPN, frame->rip);
        break;
    default: // general protection and the like, as Linux reports them
        signal_force(SIGSEGV, SI_KERNEL, 0);
    }
}

#define PF_WRITE 0x02
#define PF_FETCH 0x10

// The program touching a page that is not there, or not allowed: bring it in,
// or say it cannot be.
static void handle_user_page_fault(struct trapframe *frame) {
    // Find out what it wanted
    uintptr_t addr = read_fault_address();
    int access = PROT_READ;
    if (frame->error_code & PF_WRITE) {
        access = PROT_WRITE;
    } else if (frame->error_code & PF_FETCH) {
        access = PROT_EXEC;
    }

    // Bring the page in
    irq_enable(); // it may come from disk
    int err = vm_fault(curthread->proc->vm, addr, access);
    (void)irq_save();

    // Tell the program if that failed
    if (err == -EFAULT) {
        signal_force(SIGSEGV, SEGV_MAPERR, addr);
    } else if (err == -EACCES) {
        signal_force(SIGSEGV, SEGV_ACCERR, addr);
    } else if (err) {
        signal_force(SIGBUS, BUS_ADRERR, addr);
    }
}

#define RFLAGS_IF 0x200

// The low two bits of cs are the ring the CPU was in: 0 is the kernel's.
static bool is_from_user(struct trapframe *frame) { return frame->cs & 3; }

static bool is_in_user_copy(struct trapframe *frame) {
    return frame->rip >= (uintptr_t)__uaccess_begin &&
           frame->rip < (uintptr_t)__uaccess_end;
}

// The kernel touching user memory: fault the page in if it may sleep here,
// else, or if there is nothing to map, fail the copy at its fixup.
static bool handle_kernel_fault_on_user(struct trapframe *frame) {
    // Not a user address: not ours
    uintptr_t addr = read_fault_address();
    if (addr >= USER_TOP || !curthread->proc) {
        return false;
    }

    // Interrupts were on: page it in
    if (frame->rflags & RFLAGS_IF) {
        int access = (frame->error_code & PF_WRITE) ? PROT_WRITE : PROT_READ;
        irq_enable();
        int err = vm_fault(curthread->proc->vm, addr, access);
        (void)irq_save();
        if (!err) {
            return true;
        }
    }

    // In a copy: make it fail with EFAULT
    if (is_in_user_copy(frame)) {
        frame->rip = (uintptr_t)__uaccess_fixup;
        return true;
    }
    return false;
}

static void handle_syscall(struct trapframe *frame) {
    curthread->frame = frame;
    curthread->syscall_nr = frame->rax;
    irq_enable(); // a syscall is preemptible thread context
    frame->rax = syscall_dispatch(frame->rax, frame->rdi, frame->rsi,
                                  frame->rdx, frame->r10, frame->r8, frame->r9);
    fd_return_borrowed();
    (void)irq_save(); // trap_common's exit runs with interrupts off
}

void trap_handler(struct trapframe *frame) {
    if (frame->vector == TRAP_SYSCALL) {
        handle_syscall(frame);
    } else if (frame->vector == VECTOR_PAGE_FAULT && is_from_user(frame)) {
        handle_user_page_fault(frame);
    } else if (frame->vector == VECTOR_PAGE_FAULT &&
               handle_kernel_fault_on_user(frame)) {
        return; // resolved, or the copy fails with EFAULT
    } else if (frame->vector == VECTOR_PROTECTION && is_in_user_copy(frame)) {
        frame->rip = (uintptr_t)__uaccess_fixup; // a non-canonical address
        return;
    } else if (frame->vector < EXCEPTION_COUNT) {
        if (!is_from_user(frame)) {
            panic_on_exception(frame);
        }
        send_fault_signal(frame);
    } else {
        irq_dispatch(frame);
    }

    if (is_from_user(frame)) {
        signal_deliver(frame);
    }
}

static void set_gate(unsigned vector, trap_stub_t handler, uint8_t dpl) {
    uint64_t addr = (uint64_t)handler;

    idt[vector] = (struct interrupt_descriptor){
        .offset_low = addr & 0xffff,
        .selector = KERNEL_CS,
        .type_attr = GATE_INTERRUPT | dpl,
        .offset_mid = (addr >> 16) & 0xffff,
        .offset_high = addr >> 32,
    };
}

void idt_load() {
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) idtr = {.limit = sizeof(idt) - 1,
                                      .base = (uint64_t)&idt};

    __asm__ __volatile__("lidt %0" : : "m"(idtr));
}

void idt_init() {
    for (unsigned vector = 0; vector < TRAP_VECTORS; vector++) {
        // int3 is for user mode too, as on Linux.
        set_gate(vector, trap_stubs[vector],
                 vector == VECTOR_BREAKPOINT ? GATE_USER : 0);
    }
    idt_load();
}
