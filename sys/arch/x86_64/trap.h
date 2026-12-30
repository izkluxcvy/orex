#pragma once

#include <stdint.h>

#define TRAP_VECTORS 256
#define TRAP_SYSCALL 256 // vector tag for frames built by the syscall entry

// The exceptions the kernel has something of its own to do for.
enum {
    VECTOR_DIVIDE_ERROR = 0,
    VECTOR_BREAKPOINT = 3,
    VECTOR_INVALID_OPCODE = 6,
    VECTOR_PROTECTION = 13, // general protection
    VECTOR_PAGE_FAULT = 14,
    VECTOR_X87 = 16,
    VECTOR_SIMD = 19,
    EXCEPTION_COUNT = 32, // the vectors from here on are the devices'
};

struct trapframe {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rdi, rsi, rbp, rbx, rdx, rcx, rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip, cs, rflags, rsp, ss;
};

typedef void (*trap_stub_t)();

extern const trap_stub_t trap_stubs[TRAP_VECTORS];

void trap_handler(struct trapframe *frame);

void idt_init();
void idt_load(); // on this CPU
