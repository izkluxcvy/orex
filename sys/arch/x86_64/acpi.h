#pragma once

#include <stdint.h>

struct sdt {
    char sig[4];
    uint32_t len;
    uint8_t rev, csum;
    char oem[6], oem_table[8];
    uint32_t oem_rev, creator, creator_rev;
} __attribute__((packed));

void acpi_init(uintptr_t rsdp_pa);
const struct sdt *acpi_table(const char *sig);
