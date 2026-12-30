#include <stdint.h>

#include <acpi.h>
#include <cpu.h>
#include <ktime.h>
#include <memcmp.h>
#include <memcpy.h>
#include <printf.h>

#include "apic.h"
#include "cpufunc.h"
#include "io.h"
#include "irq.h"
#include "pmap.h"

// Off, or over again: ACPI's sleep state 5 from the FADT and the DSDT's \_S5
// package, the FADT's reset register, and what PCs have always had besides.

// --- the FADT ----------------------------------------------------------------

// Where its fields are, in bytes from its start.
#define FADT_DSDT           40
#define FADT_SMI_COMMAND    48
#define FADT_ACPI_ENABLE    52
#define FADT_PM1A_CONTROL   64
#define FADT_PM1B_CONTROL   68
#define FADT_FLAGS          112
#define FADT_RESET_REG      116
#define FADT_RESET_VALUE    128
#define FADT_X_DSDT         140
#define FADT_X_PM1A_CONTROL 172
#define FADT_X_PM1B_CONTROL 184

#define FLAG_HAS_RESET_REG (1u << 10)

// The first byte of a Generic Address Structure; its address follows at byte 4.
#define ADDRESS_IN_MEMORY 0
#define ADDRESS_IN_IO     1

// The number at an offset, or 0 in an old table too short to have it.
static uint64_t read_field(const struct acpi_table *table, size_t offset,
                           size_t size) {
    uint64_t value = 0;
    if (offset + size <= table->size) {
        memcpy(&value, (const uint8_t *)table + offset, size);
    }
    return value;
}

// A control register's port: from the extended field if that is an I/O address,
// else the old one.
static uint16_t get_control_port(const struct acpi_table *fadt,
                                 size_t extended_offset, size_t offset) {
    uint64_t address = read_field(fadt, extended_offset + 4, 8);
    if (read_field(fadt, extended_offset, 1) == ADDRESS_IN_IO && address) {
        return (uint16_t)address;
    }
    return (uint16_t)read_field(fadt, offset, 4);
}

// --- \_S5 in the DSDT --------------------------------------------------------

// The AML codes that are looked for, or read.
#define AML_ONE         0x01
#define AML_NAME        0x08
#define AML_BYTE_PREFIX 0x0a
#define AML_PACKAGE     0x12

// What to write into each control register to sleep in S5, that is, to be off.
struct sleep_types {
    uint8_t pm1a, pm1b;
};

// An integer as \_S5 has them: ZeroOp, OneOp, or a byte after BytePrefix. *pos
// goes past it.
static uint8_t read_aml_integer(const uint8_t **pos) {
    uint8_t code = *(*pos)++;
    if (code == AML_BYTE_PREFIX) {
        return *(*pos)++;
    }
    return code == AML_ONE ? 1 : 0;
}

// Whether the _S5_ at name is given its value there, and not only used.
static bool is_s5_definition(const uint8_t *name) {
    bool is_named =
        name[-1] == AML_NAME || (name[-1] == '\\' && name[-2] == AML_NAME);
    return is_named && name[4] == AML_PACKAGE;
}

// The first two elements of the package that is _S5_'s value; false if the DSDT
// has none.
static bool find_s5_types(const struct acpi_table *dsdt,
                          struct sleep_types *types) {
    const uint8_t *start = (const uint8_t *)(dsdt + 1);
    const uint8_t *end = (const uint8_t *)dsdt + dsdt->size;
    for (const uint8_t *name = start; name + 8 < end; name++) {
        if (memcmp(name, "_S5_", 4) != 0 || !is_s5_definition(name)) {
            continue;
        }
        const uint8_t *pos = name + 5;
        pos += 1 + (*pos >> 6); // the package's length, in 1 to 4 bytes
        pos++;                  // and how many elements it has
        types->pm1a = read_aml_integer(&pos);
        types->pm1b = read_aml_integer(&pos);
        return true;
    }
    return false;
}

// --- power off by ACPI -------------------------------------------------------

// The bits of a PM1 control register.
#define CONTROL_ACPI_ON     1
#define CONTROL_SLEEP_SHIFT 10 // the sleep type: 3 bits
#define CONTROL_SLEEP       (1u << 13)

#define ACPI_ON_TRIES 3000000

// Out of the BIOS's legacy mode, so that the control register is ours.
static void turn_acpi_on(const struct acpi_table *fadt, uint16_t control_port) {
    uint16_t command_port = (uint16_t)read_field(fadt, FADT_SMI_COMMAND, 4);
    uint8_t enable = (uint8_t)read_field(fadt, FADT_ACPI_ENABLE, 1);
    if ((inw(control_port) & CONTROL_ACPI_ON) || !command_port || !enable) {
        return;
    }
    outb(command_port, enable);
    for (int i = 0; i < ACPI_ON_TRIES && !(inw(control_port) & CONTROL_ACPI_ON);
         i++) {
        cpu_relax();
    }
}

static void write_sleep_type(uint16_t control_port, uint8_t type) {
    unsigned others = inw(control_port) & ~(7u << CONTROL_SLEEP_SHIFT);
    outw(control_port,
         others | (unsigned)(type & 7) << CONTROL_SLEEP_SHIFT | CONTROL_SLEEP);
}

static void try_acpi_poweroff() {
    // Find the tables
    const struct acpi_table *fadt = acpi_find_table("FACP");
    if (!fadt) {
        return;
    }
    uint64_t dsdt_paddr = read_field(fadt, FADT_X_DSDT, 8);
    if (!dsdt_paddr) {
        dsdt_paddr = read_field(fadt, FADT_DSDT, 4);
    }
    if (!dsdt_paddr) {
        return;
    }

    // Learn what to write, and where
    struct sleep_types types;
    uint16_t pm1a_port =
        get_control_port(fadt, FADT_X_PM1A_CONTROL, FADT_PM1A_CONTROL);
    uint16_t pm1b_port =
        get_control_port(fadt, FADT_X_PM1B_CONTROL, FADT_PM1B_CONTROL);
    if (!pm1a_port || !find_s5_types(phys_to_virt(dsdt_paddr), &types)) {
        return;
    }

    // Go into S5
    turn_acpi_on(fadt, pm1a_port);
    write_sleep_type(pm1a_port, types.pm1a);
    if (pm1b_port) {
        write_sleep_type(pm1b_port, types.pm1b);
    }
}

// --- stop --------------------------------------------------------------------

[[noreturn]] void machdep_stop_cpu() {
    while (1) {
        cpu_halt();
    }
}

void machdep_stop_others() {} // there is only this one so far

// From here on, only this CPU runs, and nothing interrupts it.
static void become_alone() {
    (void)irq_save();
    machdep_stop_others();
}

[[noreturn]] void machdep_halt() {
    become_alone();
    printf("halt: system halted\n");
    machdep_stop_cpu();
}

[[noreturn]] void machdep_poweroff() {
    become_alone();
    try_acpi_poweroff();

    // Without ACPI: try QEMU's and Bochs's ports
    outw(0x604, 0x2000);  // QEMU's q35 and newer i440fx, without ACPI
    outw(0xb004, 0x2000); // and older ones, and Bochs

    // Give it a second: we run on until it takes effect
    uint64_t deadline = time_get_mono() + NSEC;
    while (time_get_mono() < deadline) {
        cpu_relax();
    }

    // It did not go off: say so
    printf("poweroff: could not power off, halting...\n");
    machdep_stop_cpu();
}

// --- reset -------------------------------------------------------------------

#define PCI_RESET_PORT 0xcf9
// the keyboard controller's commands, and its status when read
#define KEYBOARD_PORT  0x64
#define KEYBOARD_BUSY  0x02
#define KEYBOARD_RESET 0xfe // the line from it to the CPU's reset
#define KEYBOARD_TRIES 100000

static void try_acpi_reset() {
    const struct acpi_table *fadt = acpi_find_table("FACP");
    if (!fadt || fadt->size <= FADT_RESET_VALUE ||
        !(read_field(fadt, FADT_FLAGS, 4) & FLAG_HAS_RESET_REG)) {
        return;
    }
    uint64_t space = read_field(fadt, FADT_RESET_REG, 1);
    uint64_t address = read_field(fadt, FADT_RESET_REG + 4, 8);
    uint8_t value = (uint8_t)read_field(fadt, FADT_RESET_VALUE, 1);
    if (!address) {
        return;
    }
    if (space == ADDRESS_IN_IO) {
        outb((uint16_t)address, value);
    } else if (space == ADDRESS_IN_MEMORY) {
        volatile uint8_t *reg = kmap_mmio(address, 1);
        if (reg) {
            *reg = value;
        }
    }
}

static void try_keyboard_reset() {
    for (int i = 0; i < KEYBOARD_TRIES && (inb(KEYBOARD_PORT) & KEYBOARD_BUSY);
         i++) {
    }
    outb(KEYBOARD_PORT, KEYBOARD_RESET);
}

// An exception with no IDT to handle it: the CPU gives up, and starts over.
static void cause_triple_fault() {
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) empty_idt = {0, 0};
    __asm__ __volatile__("lidt %0\n\tint3" : : "m"(empty_idt));
}

[[noreturn]] void machdep_reset() {
    become_alone();

    // One after another, until one works
    try_acpi_reset();
    outb(PCI_RESET_PORT, 0x02); // the kind: a hard reset
    outb(PCI_RESET_PORT, 0x06); // and go
    try_keyboard_reset();
    cause_triple_fault();
    machdep_stop_cpu();
}
