#pragma once

typedef struct __jmp_buf_tag {
    // rbx, rbp, r12-r15, rsp, rip
    unsigned long __regs[8];
    int __saved;
    unsigned long __mask;
} jmp_buf[1], sigjmp_buf[1];
