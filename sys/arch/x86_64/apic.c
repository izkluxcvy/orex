#include <stdint.h>

#include <printf.h>

#include "apic.h"
#include "cpufunc.h"
#include "io.h"
#include "irq.h"
#include "msr.h"
#include "pmap.h"

#define LAPIC_VBASE 0xFFFF'FFFF'E000'0000ULL

#define APIC_BASE_ENABLE    (1ULL << 11)
#define APIC_BASE_ADDR_MASK 0x000F'FFFF'FFFF'F000ULL

#define LAPIC_ID        0x020
#define LAPIC_VERSION   0x030
#define LAPIC_TPR       0x080
#define LAPIC_EOI       0x0b0
#define LAPIC_SVR       0x0f0
#define LAPIC_LVT_TIMER 0x320
#define LAPIC_LVT_LINT0 0x350
#define LAPIC_LVT_LINT1 0x360
#define LAPIC_LVT_ERROR 0x370
#define LAPIC_TIMER_ICR 0x380 // initial count
#define LAPIC_TIMER_CCR 0x390 // current count
#define LAPIC_TIMER_DCR 0x3e0 // divide configuration

#define TIMER_MAX_COUNT 0xFFFF'FFFF
#define SVR_ENABLE      0x100
#define LVT_MASKED      0x10000
#define LVT_PERIODIC    0x20000
#define TIMER_DIVIDE_16 0x3

#define PIC_MASTER_COMMAND 0x20
#define PIC_MASTER_DATA    0x21
#define PIC_SLAVE_COMMAND  0xa0
#define PIC_SLAVE_DATA     0xa1

#define PIT_FREQ_HZ   1193182u
#define PIT_CH2_DATA  0x42
#define PIT_COMMAND   0x43
#define PIT_GATE_PORT 0x61
#define PIT_GATE_OPEN 0x01 // channel 2 counts
#define PIT_SPEAKER   0x02
#define PIT_OUT2      0x20 // channel 2 has counted down
#define CALIBRATE_MS  50   // the PIT's 16 bits hold up to 54 ms

static volatile uint8_t *lapic;
static uint32_t timer_hz;
static uint32_t timer_counts_per_second;

static inline void lapic_write(unsigned reg, uint32_t value) {
    *(volatile uint32_t *)(lapic + reg) = value;
}

static inline uint32_t lapic_read(unsigned reg) {
    return *(volatile uint32_t *)(lapic + reg);
}

void apic_send_eoi() { lapic_write(LAPIC_EOI, 0); }

uint32_t apic_get_id() { return lapic_read(LAPIC_ID) >> 24; }

static void disable_pic() {
    outb(PIC_MASTER_COMMAND, 0x11); // ICW1: begin init, expect ICW4
    outb(PIC_SLAVE_COMMAND, 0x11);
    outb(PIC_MASTER_DATA, 0x20); // ICW2: vector offset
    outb(PIC_SLAVE_DATA, 0x28);
    outb(PIC_MASTER_DATA, 0x04); // ICW3: slave on IRQ2
    outb(PIC_SLAVE_DATA, 0x02);
    outb(PIC_MASTER_DATA, 0x01); // ICW4: 8086 mode
    outb(PIC_SLAVE_DATA, 0x01);
    outb(PIC_MASTER_DATA, 0xff); // mask everything
    outb(PIC_SLAVE_DATA, 0xff);
}

static void setup_lapic() {
    wrmsr(MSR_IA32_APIC_BASE, rdmsr(MSR_IA32_APIC_BASE) | APIC_BASE_ENABLE);

    // Software-enable the APIC and park unused local interrupts.
    lapic_write(LAPIC_SVR, SVR_ENABLE | IRQ_VECTOR_SPURIOUS);
    lapic_write(LAPIC_TPR, 0); // do not block any priority
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT0, LVT_MASKED);
    lapic_write(LAPIC_LVT_LINT1, LVT_MASKED);
    lapic_write(LAPIC_LVT_ERROR, LVT_MASKED);
}

void apic_init() {
    disable_pic();

    uint64_t base = rdmsr(MSR_IA32_APIC_BASE);
    uint64_t lapic_paddr = base & APIC_BASE_ADDR_MASK;

    if (pmap_enter_kernel(LAPIC_VBASE, lapic_paddr, PMAP_WRITE | PMAP_PCD) !=
        0) {
        printf("apic: failed to map LAPIC at 0x%lx\n", lapic_paddr);
        return;
    }
    lapic = (volatile uint8_t *)LAPIC_VBASE;

    setup_lapic();

    printf("apic: LAPIC ID %lu version %lu at 0x%lx\n",
           (unsigned long)(lapic_read(LAPIC_ID) >> 24),
           (unsigned long)(lapic_read(LAPIC_VERSION) & 0xff), lapic_paddr);
}

uint64_t tsc_hz; // measured with the LAPIC timer, against the same PIT

// Counts how far the LAPIC timer gets during a known PIT interval.
static uint32_t measure_timer_rate() {
    // Work out 50 ms in PIT ticks
    uint32_t pit_ticks = (PIT_FREQ_HZ * CALIBRATE_MS) / 1000;

    // Route channel 2 to the gate we can poll, with the speaker off.
    uint8_t gate = (inb(PIT_GATE_PORT) & ~PIT_SPEAKER) | PIT_GATE_OPEN;
    outb(PIT_GATE_PORT, gate & ~PIT_GATE_OPEN); // hold gate low
    outb(PIT_COMMAND, 0xb2); // channel 2, lo/hi byte, mode 1, binary
    outb(PIT_CH2_DATA, pit_ticks & 0xff);
    outb(PIT_CH2_DATA, pit_ticks >> 8);

    // Make the LAPIC timer divide by 16
    lapic_write(LAPIC_TIMER_DCR, TIMER_DIVIDE_16);

    // Start both
    outb(PIT_GATE_PORT, gate); // rising edge starts the one-shot
    lapic_write(LAPIC_TIMER_ICR, TIMER_MAX_COUNT);
    uint64_t start = rdtsc();

    // Wait for the PIT; the TSC's rate too
    while (!(inb(PIT_GATE_PORT) & PIT_OUT2)) {
    }
    tsc_hz = (rdtsc() - start) * (1000 / CALIBRATE_MS);

    // See how far the LAPIC timer counted
    lapic_write(LAPIC_LVT_TIMER, LVT_MASKED);
    uint32_t elapsed = TIMER_MAX_COUNT - lapic_read(LAPIC_TIMER_CCR);

    return elapsed * (1000 / CALIBRATE_MS);
}

void apic_init_timer(uint32_t hz) {
    if (!lapic) {
        return;
    }

    // Work out the counts for a tick
    timer_hz = hz;
    timer_counts_per_second = measure_timer_rate();

    uint32_t counts = timer_counts_per_second / hz;
    if (counts == 0) {
        counts = 1;
    }

    // Start it, periodic, at that count
    lapic_write(LAPIC_TIMER_DCR, TIMER_DIVIDE_16);
    lapic_write(LAPIC_LVT_TIMER, LVT_PERIODIC | IRQ_VECTOR_TIMER);
    lapic_write(LAPIC_TIMER_ICR, counts);

    printf("apic: timer %lu Hz (%lu ticks/s, count %lu), tsc %lu Hz\n",
           (unsigned long)hz, (unsigned long)timer_counts_per_second,
           (unsigned long)counts, tsc_hz);
}

uint32_t apic_get_timer_hz() { return timer_hz; }
