#include <stddef.h>
#include <stdint.h>

#include <pci.h>
#include <printf.h>

#include "pmap.h"

#define MAX_DEVICES 64
// more than fit in configuration space: a bound, against loops
#define MAX_CAPS 48

// The registers of configuration space, by offset.
#define PCI_ID      0x00
#define PCI_COMMAND 0x04
#define PCI_STATUS  0x06
#define PCI_CLASS   0x08
#define PCI_HEADER  0x0e
#define PCI_BAR0    0x10
#define PCI_CAP_PTR 0x34

#define NO_VENDOR        0xffff // read where there is no device
#define COMMAND_IO       0x1
#define COMMAND_MEMORY   0x2
#define COMMAND_MASTER   0x4
#define COMMAND_INTX_OFF 0x400
#define STATUS_CAPS      0x10
#define HEADER_TYPE      0x7f // 0 for an ordinary device, with BARs
#define HEADER_MULTI     0x80 // the slot has more functions than 0

#define BAR_IO         0x1 // I/O space, not memory
#define BAR_TYPE_MASK  0x6
#define BAR_TYPE_64BIT 0x4 // the next BAR holds the address's upper half
#define BAR_FLAGS      0xfu

// The MSI-X capability's fields, by offset, and its table's entries.
#define CAP_MSIX        0x11
#define MSIX_CONTROL    2
#define MSIX_TABLE      4
#define MSIX_ENABLE     0x8000
#define MSIX_FUNC_MASK  0x4000
#define MSIX_LAST_ENTRY 0x7ff
// which BAR the table is in; the rest is its offset there
#define MSIX_TABLE_BAR  0x7u
#define MSIX_ENTRY_SIZE 16
// an entry's words
enum { ENTRY_ADDR_LOW, ENTRY_ADDR_HIGH, ENTRY_DATA, ENTRY_MASKED };

static struct pci_dev devices[MAX_DEVICES];
static int device_count;

uint32_t pci_read32(const struct pci_dev *dev, uint8_t offset) {
    return pci_cfg_read(dev->bus, dev->slot, dev->func, offset);
}

uint16_t pci_read16(const struct pci_dev *dev, uint8_t offset) {
    return (uint16_t)(pci_read32(dev, offset) >> ((offset & 2) * 8));
}

uint8_t pci_read8(const struct pci_dev *dev, uint8_t offset) {
    return (uint8_t)(pci_read32(dev, offset) >> ((offset & 3) * 8));
}

void pci_write32(const struct pci_dev *dev, uint8_t offset, uint32_t value) {
    pci_cfg_write(dev->bus, dev->slot, dev->func, offset, value);
}

void pci_write16(const struct pci_dev *dev, uint8_t offset, uint16_t value) {
    uint32_t old = pci_read32(dev, offset);
    int shift = (offset & 2) * 8;
    pci_write32(dev, offset,
                (old & ~(0xffffu << shift)) | (uint32_t)value << shift);
}

// One BAR's base and size, by writing ones and reading back. True if it takes
// the next one too.
static bool read_bar(struct pci_dev *dev, int index) {
    // Look at memory BARs only
    uint8_t offset = PCI_BAR0 + 4 * index;
    uint32_t low = pci_read32(dev, offset);
    if (low & BAR_IO) {
        return false;
    }

    // Write all ones; the size comes back
    bool is_64bit = (low & BAR_TYPE_MASK) == BAR_TYPE_64BIT;
    bool has_high = is_64bit && index < 5;
    uint32_t high = has_high ? pci_read32(dev, offset + 4) : 0;
    pci_write32(dev, offset, 0xffff'ffff);
    uint64_t mask = pci_read32(dev, offset) & ~BAR_FLAGS;
    pci_write32(dev, offset, low);
    if (has_high) {
        pci_write32(dev, offset + 4, 0xffff'ffff);
        mask |= (uint64_t)pci_read32(dev, offset + 4) << 32;
        pci_write32(dev, offset + 4, high);
    } else {
        mask |= 0xffff'ffff'0000'0000ull;
    }

    // Keep the address and the size
    uint64_t base = ((uint64_t)high << 32) | (low & ~BAR_FLAGS);
    if (base && mask) {
        dev->bar[index] = base;
        dev->bar_size[index] = ~mask + 1;
    }
    return is_64bit;
}

// Every BAR, with decoding off meanwhile: a base of all ones must answer to
// nothing.
static void read_bars(struct pci_dev *dev) {
    uint16_t command = pci_read16(dev, PCI_COMMAND);
    pci_write16(dev, PCI_COMMAND, command & ~(COMMAND_MEMORY | COMMAND_IO));
    for (int i = 0; i < 6; i++) {
        if (read_bar(dev, i)) {
            i++;
        }
    }
    pci_write16(dev, PCI_COMMAND, command);
}

static bool has_device(uint32_t id) { return (id & 0xffff) != NO_VENDOR; }

// Records the function there, if there is one.
static void add_function(uint8_t bus, uint8_t slot, uint8_t func) {
    uint32_t id = pci_cfg_read(bus, slot, func, PCI_ID);
    if (!has_device(id) || device_count == MAX_DEVICES) {
        return;
    }

    // Record it: IDs, class, BARs
    uint32_t class = pci_cfg_read(bus, slot, func, PCI_CLASS);
    struct pci_dev *dev = &devices[device_count++];
    *dev = (struct pci_dev){.bus = bus,
                            .slot = slot,
                            .func = func,
                            .vendor = (uint16_t)id,
                            .device = id >> 16,
                            .class = class >> 24,
                            .subclass = (uint8_t)(class >> 16)};
    if ((pci_read8(dev, PCI_HEADER) & HEADER_TYPE) == 0) {
        read_bars(dev);
    }
}

// Function 0 of the slot; the seven others only if it says there may be more.
static void scan_slot(uint8_t bus, uint8_t slot) {
    if (!has_device(pci_cfg_read(bus, slot, 0, PCI_ID))) {
        return;
    }
    uint8_t header = (uint8_t)(pci_cfg_read(bus, slot, 0, PCI_HEADER) >> 16);
    int func_count = header & HEADER_MULTI ? 8 : 1;
    for (int func = 0; func < func_count; func++) {
        add_function(bus, slot, func);
    }
}

void pci_init() {
    if (pci_cfg_init() != 0) {
        printf("pci: no configuration space\n");
        return;
    }
    for (int bus = 0; bus < 256; bus++) {
        for (int slot = 0; slot < 32; slot++) {
            scan_slot(bus, slot);
        }
    }
    printf("pci: %d devices\n", device_count);
}

struct pci_dev *pci_get_device(int index) {
    return index >= 0 && index < device_count ? &devices[index] : nullptr;
}

uint8_t pci_find_cap(const struct pci_dev *dev, uint8_t id, uint8_t from) {
    if (!(pci_read16(dev, PCI_STATUS) & STATUS_CAPS)) {
        return 0;
    }
    // Follow the list: each has its ID, then the next one's offset
    uint8_t cap = pci_read8(dev, from ? from + 1 : PCI_CAP_PTR);
    for (int i = 0; cap && i < MAX_CAPS; i++) {
        cap &= 0xfc;
        if (pci_read8(dev, cap) == id) {
            return cap;
        }
        cap = pci_read8(dev, cap + 1);
    }
    return 0;
}

void pci_enable(const struct pci_dev *dev) {
    pci_write16(dev, PCI_COMMAND,
                pci_read16(dev, PCI_COMMAND) | COMMAND_MEMORY | COMMAND_MASTER);
}

void *pci_map_bar(const struct pci_dev *dev, int bar, uint64_t offset,
                  size_t len) {
    if (bar < 0 || bar > 5 || !dev->bar[bar] ||
        offset + len > dev->bar_size[bar]) {
        return nullptr;
    }
    return kmap_mmio(dev->bar[bar] + offset, len);
}

int pci_route_msix(const struct pci_dev *dev, unsigned entry, uint8_t vector) {
    // Find the MSI-X capability
    uint8_t cap = pci_find_cap(dev, CAP_MSIX, 0);
    if (!cap) {
        return -1;
    }

    // Read its control, and the table's place
    uint16_t control = pci_read16(dev, cap + MSIX_CONTROL);
    uint32_t table = pci_read32(dev, cap + MSIX_TABLE);
    if (entry > (control & MSIX_LAST_ENTRY)) {
        return -1;
    }

    // Map the entry
    int bar = table & MSIX_TABLE_BAR;
    uint64_t offset = (table & ~MSIX_TABLE_BAR) + MSIX_ENTRY_SIZE * entry;
    volatile uint32_t *words = pci_map_bar(dev, bar, offset, MSIX_ENTRY_SIZE);
    if (!words) {
        return -1;
    }

    // Write the address and data: the vector
    uint64_t addr;
    uint32_t data;
    if (pci_get_msi_message(vector, &addr, &data) != 0) {
        return -1; // the machine has no way for them
    }
    words[ENTRY_ADDR_LOW] = (uint32_t)addr;
    words[ENTRY_ADDR_HIGH] = addr >> 32;
    words[ENTRY_DATA] = data;

    // Unmask it; turn MSI-X on and INTx off
    words[ENTRY_MASKED] = 0;
    pci_write16(dev, cap + MSIX_CONTROL,
                (control | MSIX_ENABLE) & ~MSIX_FUNC_MASK);
    pci_write16(dev, PCI_COMMAND,
                pci_read16(dev, PCI_COMMAND) | COMMAND_INTX_OFF);
    return 0;
}
