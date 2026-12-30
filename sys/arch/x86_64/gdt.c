#include <stdint.h>

#include <cpu.h>

#include "msr.h"
#include "segment.h"

// Each CPU's: null, kernel code, kernel data, user data, user code, TSS (two
// slots)
static struct segment_descriptor cpu_gdt[MAXCPU][7];

static struct tss cpu_tss[MAXCPU];

static void set_code_segment(struct segment_descriptor *desc) {
    desc->type = 0xA; // Code segment
    desc->system = 1; // Code/data segment, Execute/Read
    desc->dpl = 0;    // Kernel level
    desc->present = 1;
    desc->available = 0;
    desc->long_mode = 1;    // 64-bit code segment
    desc->default_size = 0; // 64-bit code segment
    desc->granularity = 1;  // 4KB granularity
}

static void set_data_segment(struct segment_descriptor *desc) {
    set_code_segment(desc);
    desc->type = 0x2;       // Data segment, Read/Write
    desc->long_mode = 0;    // Not a code segment
    desc->default_size = 1; // Not a code segment
}

static void load_gdt(struct segment_descriptor *gdt) {
    struct {
        uint16_t limit;
        uint64_t base;
    } __attribute__((packed)) gdtr = {.limit = sizeof(cpu_gdt[0]) - 1,
                                      .base = (uint64_t)gdt};

    __asm__ __volatile__("lgdt %0" : : "m"(gdtr));
}

static void reload_segments() {
    __asm__ __volatile__("push %0\n\t"
                         "lea rax, [rip + 1f]\n\t"
                         "push rax\n\t"
                         "retfq\n\t"
                         "1:\n\t"
                         "mov ax, %1\n\t"
                         "mov ds, ax\n\t"
                         "mov es, ax\n\t"
                         "mov ss, ax\n\t"
                         "mov fs, ax\n\t"
                         "mov gs, ax\n\t"
                         :
                         : "i"(KERNEL_CS), "i"(KERNEL_DS)
                         : "rax", "memory");
}

static void set_tss(struct segment_descriptor *desc, struct tss *tss) {
    uint64_t base = (uint64_t)tss;
    uint64_t limit = sizeof(*tss) - 1;

    *desc = (struct segment_descriptor){
        .limit_low = limit & 0xffff,
        .base_low = base & 0xffff,
        .base_mid = (base >> 16) & 0xff,
        .type = 0x9, // available 64-bit TSS
        .present = 1,
        .limit_high = (limit >> 16) & 0xf,
        .base_high = (base >> 24) & 0xff,
    };
    *(uint64_t *)(desc + 1) = base >> 32;
}

void tss_set_rsp0(uint64_t rsp0) { cpu_tss[curcpu()->id].rsp0 = rsp0; }

// Where curcpu() looks: loading the gs selector clears it, so after that too.
void cpu_set_gs(struct cpu *cpu) {
    cpu->self = cpu;
    wrmsr(MSR_GS_BASE, (uint64_t)cpu);
}

void gdt_init_cpu(struct cpu *cpu) {
    struct segment_descriptor *gdt = cpu_gdt[cpu->id];

    // Set up kernel code and data
    gdt[0] = (struct segment_descriptor){0};
    set_code_segment(&gdt[1]);
    set_data_segment(&gdt[2]);

    // Set up user code and data, and the TSS
    set_data_segment(&gdt[3]);
    gdt[3].dpl = 3;
    set_code_segment(&gdt[4]);
    gdt[4].dpl = 3;

    // no I/O permission bitmap
    cpu_tss[cpu->id].iomap_base = sizeof(struct tss);
    set_tss(&gdt[5], &cpu_tss[cpu->id]);

    // Load them
    load_gdt(gdt);
    reload_segments();
    cpu_set_gs(cpu);
    __asm__ __volatile__("ltr %0" : : "r"((uint16_t)TSS_SEL));
}

void gdt_init() { gdt_init_cpu(&cpus[0]); }
