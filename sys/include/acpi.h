#pragma once

#include <stdint.h>

// What every ACPI table begins with.
struct acpi_table {
    char signature[4];
    uint32_t size; // of the whole table
    uint8_t revision, checksum;
    char oem_id[6], oem_table_id[8];
    uint32_t oem_revision, creator_id, creator_revision;
} __attribute__((packed));

void acpi_init(uintptr_t rsdp_paddr); // 0: no ACPI
// The first table with that signature, or null.
const struct acpi_table *acpi_find_table(const char signature[4]);
