#pragma once

#include <stddef.h>
#include <stdint.h>

// PCI devices, found once at start through the machine's configuration space.
struct pci_dev {
    uint8_t bus, slot, func;
    uint16_t vendor, device;
    uint8_t class, subclass;
    uint64_t bar[6]; // physical base of each memory BAR, 0 for none or I/O
    uint64_t bar_size[6];
};

void pci_init();
struct pci_dev *pci_get_device(int index); // null past the last

uint32_t pci_read32(const struct pci_dev *dev, uint8_t offset);
uint16_t pci_read16(const struct pci_dev *dev, uint8_t offset);
uint8_t pci_read8(const struct pci_dev *dev, uint8_t offset);
void pci_write32(const struct pci_dev *dev, uint8_t offset, uint32_t value);
void pci_write16(const struct pci_dev *dev, uint8_t offset, uint16_t value);

// A capability's offset in configuration space, after `from` (0 for the first);
// 0 if none.
uint8_t pci_find_cap(const struct pci_dev *dev, uint8_t id, uint8_t from);
// Memory decoding and bus mastering on.
void pci_enable(const struct pci_dev *dev);
// A memory BAR's range, mapped uncached; null if it has none so big.
void *pci_map_bar(const struct pci_dev *dev, int bar, uint64_t offset,
                  size_t len);
// The machine's side (arch/*/pci_md.c): configuration space, reached by a
// mechanism of its own once ready (0); and a message interrupt's address and
// data for `vector` to this CPU (0, or -1 when it has none).
int pci_cfg_init();
uint32_t pci_cfg_read(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void pci_cfg_write(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset,
                   uint32_t value);
int pci_get_msi_message(uint8_t vector, uint64_t *addr, uint32_t *data);

// MSI-X on, entry `entry` of its table sending `vector` to this CPU; 0, or -1
// without MSI-X.
int pci_route_msix(const struct pci_dev *dev, unsigned entry, uint8_t vector);
