#include <stdint.h>

#include <acpi.h>
#include <memcmp.h>
#include <memcpy.h>

#include "pmap.h"

// The firmware's tables, by the root the loader found: what CPUs there are, and
// how to power off.

struct rsdp {
    char signature[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_paddr;
    uint32_t size;
    uint64_t xsdt_paddr;
} __attribute__((packed));

static uintptr_t rsdp_paddr;

void acpi_init(uintptr_t paddr) { rsdp_paddr = paddr; }

const struct acpi_table *acpi_find_table(const char signature[4]) {
    if (!rsdp_paddr) {
        return nullptr;
    }

    // Find the root table: the XSDT with addresses of 8 bytes, or the RSDT with
    // 4
    const struct rsdp *rsdp = phys_to_virt(rsdp_paddr);
    bool has_xsdt = rsdp->revision >= 2 && rsdp->xsdt_paddr;
    const struct acpi_table *root =
        phys_to_virt(has_xsdt ? rsdp->xsdt_paddr : rsdp->rsdt_paddr);
    size_t address_size = has_xsdt ? 8 : 4;

    // Look at each table it points to
    const uint8_t *next = (const uint8_t *)(root + 1);
    const uint8_t *end = (const uint8_t *)root + root->size;
    for (; next + address_size <= end; next += address_size) {
        uint64_t paddr = 0;
        memcpy(&paddr, next, address_size);
        const struct acpi_table *table = phys_to_virt(paddr);
        if (memcmp(table->signature, signature, 4) == 0) {
            return table;
        }
    }
    return nullptr;
}
