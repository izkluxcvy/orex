#include <stdint.h>

#include <cpu.h>
#include <memcpy.h>
#include <printf.h>

#include "acpi.h"
#include "apic.h"
#include "io.h"
#include "irq.h"
#include "pmap.h"

#define FADT_SMI_CMD     48
#define FADT_ACPI_ENABLE 52
#define FADT_PM1A_CNT    64
#define FADT_PM1B_CNT    68
#define FADT_FLAGS       112
#define FADT_RESET_REG   116
#define FADT_RESET_VALUE 128
#define FADT_X_DSDT      148
#define FADT_X_PM1A_CNT  180
#define FADT_X_PM1B_CNT  192
#define FADT_DSDT        40

#define RESET_REG_SUP (1U << 10)
#define SCI_EN        1
#define SLP_EN        (1U << 13)
#define GAS_MEMORY    0
#define GAS_IO        1

static uint32_t get32(const struct sdt *t, unsigned off) {
    uint32_t v = 0;
    if (off + 4 <= t->len) {
        memcpy(&v, (const uint8_t *)t + off, 4);
    }
    return v;
}

static uint64_t get64(const struct sdt *t, unsigned off) {
    uint64_t v = 0;
    if (off + 8 <= t->len) {
        memcpy(&v, (const uint8_t *)t + off, 8);
    }
    return v;
}

static uint16_t cnt_port(const struct sdt *f, unsigned x_off, unsigned off) {
    const uint8_t *g = (const uint8_t *)f + x_off;
    if (x_off + 12 <= f->len && g[0] == GAS_IO && get64(f, x_off + 4)) {
        return (uint16_t)get64(f, x_off + 4);
    }
    return (uint16_t)get32(f, off);
}

static const uint8_t *aml_byte(const uint8_t *p, uint8_t *v) {
    if (*p == 0x0a) {
        *v = p[1];
        return p + 2;
    }
    *v = *p == 0x01 ? 1 : 0;
    return p + 1;
}

static int s5_values(const struct sdt *dsdt, uint8_t *a, uint8_t *b) {
    const uint8_t *p = (const uint8_t *)dsdt + sizeof(*dsdt);
    const uint8_t *end = (const uint8_t *)dsdt + dsdt->len;
    for (; p + 8 < end; p++) {
        if (p[0] != '_' || p[1] != 'S' || p[2] != '5' || p[3] != '_') {
            continue;
        }
        if (!(p[-1] == 0x08 || (p[-1] == '\\' && p[-2] == 0x08)) ||
            p[4] != 0x12) {
            continue;
        }
        const uint8_t *q = p + 5;
        q += 1 + (*q >> 6);
        q++;
        q = aml_byte(q, a);
        aml_byte(q, b);
        return 0;
    }
    return -1;
}

static void others_stop() {}

[[noreturn]] static void stop() {
    for (;;) {
        __asm__ __volatile__("cli\n\thlt");
    }
}

void machdep_stop_handler() { stop(); }

void machdep_stop_others() { others_stop(); }

[[noreturn]] void machdep_halt() {
    (void)irq_save();
    others_stop();
    printf("halt: system halted\n");
    stop();
}

[[noreturn]] void machdep_poweroff() {
    (void)irq_save();
    others_stop();

    // Try ACPI
    const struct sdt *f = acpi_table("FACP");
    if (f) {
        uint64_t dsdt_pa =
            get64(f, FADT_X_DSDT) ? get64(f, FADT_X_DSDT) : get32(f, FADT_DSDT);
        const struct sdt *dsdt = dsdt_pa ? phys_to_virt(dsdt_pa) : nullptr;
        uint8_t a = 0, b = 0;
        uint16_t pm1a = cnt_port(f, FADT_X_PM1A_CNT, FADT_PM1A_CNT);
        uint16_t pm1b = cnt_port(f, FADT_X_PM1B_CNT, FADT_PM1B_CNT);
        if (dsdt && pm1a && s5_values(dsdt, &a, &b) == 0) {
            uint32_t smi = get32(f, FADT_SMI_CMD);
            uint8_t en = ((const uint8_t *)f)[FADT_ACPI_ENABLE];
            if (!(inw(pm1a) & SCI_EN) && smi && en) {
                outb((uint16_t)smi, en);
                for (int i = 0; i < 3000000 && !(inw(pm1a) & SCI_EN); i++) {
                    __asm__ __volatile__("pause");
                }
            }
            outw(pm1a, (uint16_t)((inw(pm1a) & ~(7U << 10)) |
                                  (uint32_t)(a & 7) << 10 | SLP_EN));
            if (pm1b) {
                outw(pm1b, (uint16_t)((inw(pm1b) & ~(7U << 10)) |
                                      (uint32_t)(a & 7) << 10 | SLP_EN));
            }
        }
    }

    // Try QEMU's port
    outw(0x604, 0x2000);

    // Try Bochs's port
    outw(0xb004, 0x2000);

    printf("poweroff: could not power off, halting...\n");
    stop();
}

[[noreturn]] void machdep_reset() {
    (void)irq_save();
    others_stop();

    // Try ACPI
    const struct sdt *f = acpi_table("FACP");
    if (f && f->len >= FADT_RESET_VALUE + 1 &&
        (get32(f, FADT_FLAGS) & RESET_REG_SUP)) {
        const uint8_t *g = (const uint8_t *)f + FADT_RESET_REG;
        uint64_t at = get64(f, FADT_RESET_REG + 4);
        uint8_t val = ((const uint8_t *)f)[FADT_RESET_VALUE];
        if (g[0] == GAS_IO && at) {
            outb((uint16_t)at, val);
        } else if (g[0] == GAS_MEMORY && at) {
            volatile uint8_t *r = kmap_mmio(at, 1);
            if (r) {
                *r = val;
            }
        }
    }

    // Try PCI
    outb(0xcf9, 0x02);
    outb(0xcf9, 0x06);

    // Try keyboard controller
    for (int i = 0; i < 100000 && (inb(0x64) & 0x02); i++) {
    }
    outb(0x64, 0xfe);

    // Last: triple fault
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) none = {0, 0};
    __asm__ __volatile__("lidt %0\n\tint3" : : "m"(none));
    stop();
}
