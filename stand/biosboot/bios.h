#pragma once

#include <stdint.h>

// A BIOS interrupt's registers in and out; 48 bytes, as entry.S copies them.
struct bios_regs {
    uint32_t eax, ebx, ecx, edx, esi, edi, ebp;
    uint16_t ds, es;
    uint32_t eflags;
    uint32_t pad[3];
};

static_assert(sizeof(struct bios_regs) == 48);

// The interrupt in real mode, *regs in and out; the flags after it (CF is bit
// 0).
uint32_t bios_call(int interrupt, struct bios_regs *regs);
