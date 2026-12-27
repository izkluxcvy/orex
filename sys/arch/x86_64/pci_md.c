#include <stdint.h>

#include <pci.h>

#include "apic.h"
#include "io.h"

#define CONFIG_ADDR 0xcf8
#define CONFIG_DATA 0xcfc

static uint32_t addr_of(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off) {
    return 0x8000'0000U | (uint32_t)bus << 16 | (uint32_t)slot << 11 |
           (uint32_t)func << 8 | (off & 0xfc);
}

int pci_cfg_init() { return 0; }

uint32_t pci_cfg_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off) {
    outl(CONFIG_ADDR, addr_of(bus, slot, func, off));
    return inl(CONFIG_DATA);
}

void pci_cfg_write(uint8_t bus, uint8_t slot, uint8_t func, uint8_t off,
                   uint32_t v) {
    outl(CONFIG_ADDR, addr_of(bus, slot, func, off));
    outl(CONFIG_DATA, v);
}

int pci_msi_message(uint8_t vector, uint64_t *addr, uint32_t *data) {
    *addr = 0xfee0'0000U | apic_id() << 12;
    *data = vector;
    return 0;
}
