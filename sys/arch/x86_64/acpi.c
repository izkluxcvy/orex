#include <stdint.h>

#include <memcpy.h>

#include "acpi.h"
#include "pmap.h"

struct rsdp {
    char sig[8];
    uint8_t csum;
    char oem[6];
    uint8_t rev;
    uint32_t rsdt;
    uint32_t len;
    uint64_t xsdt;
} __attribute__((packed));

static uintptr_t rsdp;

void acpi_init(uintptr_t rsdp_pa) { rsdp = rsdp_pa; }

const struct sdt *acpi_table(const char *sig) {
    if (!rsdp) {
        return nullptr;
    }

    // Choose root table: XSDT or RSDT
    const struct rsdp *r = phys_to_virt(rsdp);
    bool x = r->rev >= 2 && r->xsdt;
    const struct sdt *root = phys_to_virt(x ? r->xsdt : r->rsdt);
    unsigned n = (root->len - sizeof(*root)) / (x ? 8 : 4);
    const uint8_t *ents = (const uint8_t *)(root + 1);

    // Probe each entry
    for (unsigned i = 0; i < n; i++) {
        uint64_t pa = 0;
        memcpy(&pa, ents + i * (x ? 8 : 4), x ? 8 : 4);
        const struct sdt *t = phys_to_virt(pa);
        if (t->sig[0] == sig[0] && t->sig[1] == sig[1] && t->sig[2] == sig[2] &&
            t->sig[3] == sig[3]) {
            return t;
        }
    }
    return nullptr;
}
