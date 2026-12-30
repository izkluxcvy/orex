#include <stdint.h>

#include <pci.h>

#include "apic.h"
#include "io.h"

// Configuration mechanism #1: an address to port 0xcf8, the dword through
// 0xcfc.

#define CONFIG_ADDR 0xcf8
#define CONFIG_DATA 0xcfc
#define CONFIG_ON   0x8000'0000u // the address is for configuration space

#define LAPIC_MSI_BASE 0xfee0'0000u // the CPU's APIC ID goes in at bit 12

static uint32_t make_config_addr(uint8_t bus, uint8_t slot, uint8_t func,
                                 uint8_t offset) {
    return CONFIG_ON | (uint32_t)bus << 16 | (uint32_t)slot << 11 |
           (uint32_t)func << 8 | (offset & 0xfc);
}

int pci_cfg_init() { return 0; }

uint32_t pci_cfg_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    outl(CONFIG_ADDR, make_config_addr(bus, slot, func, offset));
    return inl(CONFIG_DATA);
}

void pci_cfg_write(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset,
                   uint32_t value) {
    outl(CONFIG_ADDR, make_config_addr(bus, slot, func, offset));
    outl(CONFIG_DATA, value);
}

// To this CPU's local APIC, at its fixed address.
int pci_get_msi_message(uint8_t vector, uint64_t *addr, uint32_t *data) {
    *addr = LAPIC_MSI_BASE | apic_get_id() << 12;
    *data = vector;
    return 0;
}
