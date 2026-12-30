#pragma once

#include <stddef.h>
#include <stdint.h>

struct framebuffer {
    uintptr_t base;
    size_t size;
    size_t width;
    size_t height;
    size_t pixels_per_scanline;
    size_t pixel_format; // 0: RGB, 1: BGR
};

enum mem_type {
    MEM_USABLE,
    MEM_RESERVED,
};

struct memmap_entry {
    uintptr_t base;
    size_t size;
    enum mem_type type;
};

struct boot_info {
    struct framebuffer framebuffer;
    struct memmap_entry *memmap;
    size_t memmap_count;
    uintptr_t kernel_phys_base;
    uintptr_t kernel_virt_base;
    size_t kernel_size;
    uintptr_t acpi_rsdp; // physical; 0 if the firmware has none
    char cmdline[256];   // cmdline.txt beside the kernel: root=... console=...
    uintptr_t initrd_base; // initrd.img beside it, physical, if there is one
    size_t initrd_size;
};
