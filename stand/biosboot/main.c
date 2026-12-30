#include <stddef.h>
#include <stdint.h>

#include <boot_info.h>
#include <paging.h>

#include "../lib/elf.h"
#include "../lib/printf.h"
#include "bios.h"

// stage2 for a BIOS: what the kernel needs to know, in a boot_info, from what
// the BIOS says; the kernel and its command line from the disk's EFI system
// partition.

// the kernel's first page tables: reserved for good
#define POOL_BASE   0x100000
#define POOL_PAGES  256
#define KERNEL_BASE 0x200000 // where the kernel goes, 2 MiB aligned as it wants
// where kernel.elf is read to first, at 64 MiB: free again after
#define FILE_BUF    0x4000000
#define INITRD_BASE 0x8000000 // initrd.img, at 128 MiB: the kernel's to keep
// the kernel may have [LOW_FREE_START, LOW_FREE_END) of the first MiB
#define LOW_FREE_START     0x1000
#define LOW_FREE_END       0x7000
#define MAX_MEMMAP_ENTRIES 128 // the BIOS's memory ranges, and the kernel's

static uint8_t drive; // the BIOS's number for the disk this came from
static char cmdline[256];

static struct boot_info boot_info;
static struct memmap_entry memmap[MAX_MEMMAP_ENTRIES];
static struct mem_range ranges[MAX_MEMMAP_ENTRIES + 1];
static size_t memmap_count, range_count;
static uint64_t initrd_size;

uintptr_t kernel_phys_base;
uintptr_t kernel_virt_base;
size_t kernel_size;
struct page_pool paging_pool;

static void *memcpy_(void *dest, const void *src, size_t n) {
    uint8_t *dest_bytes = dest;
    const uint8_t *src_bytes = src;
    while (n--) {
        *dest_bytes++ = *src_bytes++;
    }
    return dest;
}

static bool mem_equal(const void *a, const void *b, size_t n) {
    const uint8_t *a_bytes = a, *b_bytes = b;
    for (size_t i = 0; i < n; i++) {
        if (a_bytes[i] != b_bytes[i]) {
            return false;
        }
    }
    return true;
}

// --- output: COM1, and the BIOS's screen until the framebuffer takes it ------

static inline void outb(uint16_t port, uint8_t value) {
    __asm__ __volatile__("out %1, %0" ::"a"(value), "Nd"(port));
}
static inline uint8_t inb(uint16_t port) {
    uint8_t value;
    __asm__ __volatile__("in %0, %1" : "=a"(value) : "Nd"(port));
    return value;
}

static bool text_screen = true;

static void putc_serial_and_screen(char c) {
    while (!(inb(0x3f8 + 5) & 0x20)) {
    }
    outb(0x3f8, c);
    if (text_screen) {
        struct bios_regs regs = {.eax = 0x0e00 | (uint8_t)c, .ebx = 7};
        bios_call(0x10, &regs);
    }
}

static void serial_init() {
    outb(0x3f8 + 1, 0x00);
    outb(0x3f8 + 3, 0x80);
    outb(0x3f8 + 0, 0x01); // 115200 baud, as the kernel has it
    outb(0x3f8 + 1, 0x00);
    outb(0x3f8 + 3, 0x03);
    outb(0x3f8 + 2, 0xc7);
    outb(0x3f8 + 4, 0x0b);
}

[[noreturn]] static void die(const char *why) {
    printf("stage2: %s\n", why);
    while (1) {
        __asm__ __volatile__("hlt");
    }
}

// --- memory: E820 ------------------------------------------------------------

// what one call fills, in the low page real mode reaches
#define E820_BUF 0x7a00

struct e820_entry {
    uint64_t base, size;
    uint32_t type, attr;
} __attribute__((packed));

static void add_memmap_entry(uint64_t base, uint64_t size, enum mem_type type) {
    if (size && memmap_count < MAX_MEMMAP_ENTRIES) {
        memmap[memmap_count++] =
            (struct memmap_entry){.base = base, .size = size, .type = type};
    }
}

// A usable range, less what must stay: the first MiB but for
// [LOW_FREE_START, LOW_FREE_END), the page tables' pool, the kernel, and the
// initrd.
static void add_usable_range(uint64_t base, uint64_t end) {
    // List the ranges to keep
    static const uint64_t kept_ranges[][2] = {
        {0, LOW_FREE_START}, {LOW_FREE_END, POOL_BASE + POOL_PAGES * 4096ULL}};
    uint64_t kernel_end =
        KERNEL_BASE + ((kernel_size + 0x1fffff) & ~0x1fffffULL);
    uint64_t initrd_end = INITRD_BASE + ((initrd_size + 0xfff) & ~0xfffULL);
    for (uint64_t addr = base; addr < end;) {
        // Find where addr is: inside a kept range, or before one
        uint64_t usable_end = end, kept_until = 0;
        for (int i = 0; i < 4; i++) {
            uint64_t kept_start = i < 2    ? kept_ranges[i][0]
                                  : i == 2 ? KERNEL_BASE
                                           : INITRD_BASE;
            uint64_t kept_end = i < 2    ? kept_ranges[i][1]
                                : i == 2 ? kernel_end
                                         : initrd_end;
            if (kept_start == kept_end) {
                continue;
            }
            if (addr >= kept_start && addr < kept_end) {
                kept_until = kept_end > kept_until ? kept_end : kept_until;
            } else if (kept_start > addr && kept_start < usable_end) {
                usable_end = kept_start;
            }
        }

        // Mark it reserved up to the range's end
        if (kept_until) {
            add_memmap_entry(addr, (kept_until < end ? kept_until : end) - addr,
                             MEM_RESERVED);
            addr = kept_until;
            continue;
        }

        // Mark it usable up to the next range
        add_memmap_entry(addr, usable_end - addr, MEM_USABLE);
        addr = usable_end;
    }
}

static struct e820_entry e820_entries[MAX_MEMMAP_ENTRIES];
static int e820_count;

static void e820_read() {
    uint32_t next = 0;
    do {
        struct bios_regs regs = {.eax = 0xe820,
                                 .ebx = next,
                                 .ecx = 24,
                                 .edx = 0x534d4150,
                                 .edi = E820_BUF};
        uint32_t flags = bios_call(0x15, &regs);
        if ((flags & 1) || regs.eax != 0x534d4150 ||
            e820_count == MAX_MEMMAP_ENTRIES) {
            printf("stage2: e820 read failed, fl=%x, eax=%x, ne820=%d\n", flags,
                   regs.eax, e820_count);
            break;
        }
        memcpy_(&e820_entries[e820_count++], (void *)E820_BUF,
                sizeof(struct e820_entry));
        next = regs.ebx;
    } while (next);
    if (!e820_count) {
        die("no e820 memory map");
    }
}

// The kernel's map: after the kernel is placed, so that its sectors are left
// out.
static void build_memmap() {
    for (int i = 0; i < e820_count; i++) {
        struct e820_entry *entry = &e820_entries[i];
        if (entry->type == 1) {
            add_usable_range(entry->base, entry->base + entry->size);
        } else {
            add_memmap_entry(entry->base, entry->size, MEM_RESERVED);
        }
        ranges[range_count++] = (struct mem_range){entry->base, entry->size};
    }
}

static bool is_usable_range(uint64_t base, uint64_t size) {
    for (int i = 0; i < e820_count; i++) {
        if (e820_entries[i].type == 1 && base >= e820_entries[i].base &&
            base + size <= e820_entries[i].base + e820_entries[i].size) {
            return true;
        }
    }
    return false;
}

// --- the disk: LBA reads through a buffer below 1 MiB ------------------------

#define DAP      0x7b80
#define DISK_BUF 0x50000 // 64 KiB, segment 0x5000, below long mode's stack
#define SECTOR   512

struct dap {
    uint8_t size, zero;
    uint16_t sector_count, offset, segment;
    uint64_t lba;
} __attribute__((packed));

// Sectors by their numbers, in LBA: read below 1 MiB, where the BIOS can, then
// copied out.
static void disk_read(uint64_t lba, uint32_t count, void *dest) {
    uint8_t *out = dest;
    while (count) {
        // what 64 KiB holds, and a BIOS takes
        uint32_t chunk = count > 127 ? 127 : count;
        *(struct dap *)DAP = (struct dap){16, 0, chunk, 0, DISK_BUF >> 4, lba};
        struct bios_regs regs = {.eax = 0x4200, .edx = drive, .esi = DAP};
        if (bios_call(0x13, &regs) & 1) {
            die("disk read failed");
        }
        memcpy_(out, (uint8_t *)DISK_BUF, chunk * SECTOR);
        out += chunk * SECTOR, lba += chunk, count -= chunk;
    }
}

// --- the EFI system partition, by GPT, and its FAT32 -------------------------

static const uint8_t esp_type_guid[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8,
                                          0xd2, 0x11, 0xba, 0x4b, 0x00, 0xa0,
                                          0xc9, 0x3e, 0xc9, 0x3b};

static uint64_t find_esp() {
    // Read the GPT header
    static uint8_t sector[SECTOR];
    disk_read(1, 1, sector);
    if (!mem_equal(sector, "EFI PART", 8)) {
        die("no GPT on the boot disk");
    }

    // Look for the ESP in the entries
    uint64_t table_lba = *(uint64_t *)(sector + 72);
    uint32_t entry_count = *(uint32_t *)(sector + 80);
    uint32_t entry_size = *(uint32_t *)(sector + 84);
    for (uint32_t i = 0; i < entry_count && i < 128; i++) {
        uint64_t offset = (uint64_t)i * entry_size;
        disk_read(table_lba + offset / SECTOR, 1, sector);
        const uint8_t *entry = sector + offset % SECTOR;
        if (mem_equal(entry, esp_type_guid, 16)) {
            return *(uint64_t *)(entry + 32);
        }
    }
    die("no EFI system partition");
}

static struct {
    uint64_t partition_lba, fat_lba, data_lba;
    uint32_t sectors_per_cluster, root_cluster;
} fat;

static void fat_init(uint64_t partition_lba) {
    static uint8_t bpb[SECTOR];
    disk_read(partition_lba, 1, bpb);
    uint16_t bytes_per_sector = *(uint16_t *)(bpb + 11);
    uint16_t reserved_sectors = *(uint16_t *)(bpb + 14);
    uint32_t sectors_per_fat = *(uint32_t *)(bpb + 36);
    if (bytes_per_sector != SECTOR || bpb[510] != 0x55 || bpb[511] != 0xaa ||
        !sectors_per_fat) {
        die("the EFI system partition is not FAT32");
    }
    fat.partition_lba = partition_lba;
    fat.sectors_per_cluster = bpb[13];
    fat.fat_lba = partition_lba + reserved_sectors;
    fat.data_lba = fat.fat_lba + (uint64_t)bpb[16] * sectors_per_fat;
    fat.root_cluster = *(uint32_t *)(bpb + 44);
}

static uint32_t fat_next_cluster(uint32_t cluster) {
    static uint8_t sector[SECTOR];
    static uint64_t cached_lba = ~0ULL;
    uint64_t lba = fat.fat_lba + cluster * 4ULL / SECTOR;
    if (lba != cached_lba) {
        disk_read(lba, 1, sector);
        cached_lba = lba;
    }
    return *(uint32_t *)(sector + cluster * 4 % SECTOR) & 0x0fffffff;
}

// The file's clusters to dest, runs of them in one read, no more than size;
// what it got.
static uint64_t fat_read_chain(uint32_t cluster, uint64_t size, uint8_t *dest) {
    // a run that would go past size lands here first
    static uint8_t tail_buf[32 * 1024];
    uint64_t bytes_read = 0,
             cluster_size = (uint64_t)fat.sectors_per_cluster * SECTOR;
    while (cluster >= 2 && cluster < 0x0ffffff8 && bytes_read < size) {
        // Find a run of consecutive clusters
        uint32_t first_cluster = cluster, run_length = 1;
        while ((cluster = fat_next_cluster(cluster)) ==
                   first_cluster + run_length &&
               run_length < 64 / fat.sectors_per_cluster) {
            run_length++;
        }

        // Read it; the last one through a buffer
        uint64_t run_size = run_length * cluster_size;
        uint64_t lba = fat.data_lba +
                       (uint64_t)(first_cluster - 2) * fat.sectors_per_cluster;
        if (bytes_read + run_size <= size) {
            disk_read(lba, run_length * fat.sectors_per_cluster,
                      dest + bytes_read);
            bytes_read += run_size;
        } else {
            disk_read(lba, run_length * fat.sectors_per_cluster, tail_buf);
            memcpy_(dest + bytes_read, tail_buf, size - bytes_read);
            bytes_read = size;
        }
    }
    return bytes_read;
}

// A file in the root directory by its 8.3 name, as "KERNEL  ELF"; 0 if not
// there.
static uint64_t fat_read_file(const char name[11], uint8_t *dest,
                              uint64_t max_size) {
    // Read the root directory
    static uint8_t root_dir[64 * 1024];
    uint64_t dir_size =
        fat_read_chain(fat.root_cluster, sizeof root_dir, root_dir);
    for (uint64_t offset = 0; offset + 32 <= dir_size && root_dir[offset];
         offset += 32) {
        // Skip deleted entries, long names, others
        const uint8_t *entry = root_dir + offset;
        if (entry[0] == 0xe5 || (entry[11] & 0x0f) == 0x0f ||
            !mem_equal(entry, name, 11)) {
            continue;
        }

        // Found: read its clusters
        uint32_t cluster = (uint32_t)(*(uint16_t *)(entry + 20)) << 16 |
                           *(uint16_t *)(entry + 26);
        uint32_t size = *(uint32_t *)(entry + 28);
        if (size > max_size) {
            die("file too large");
        }
        return fat_read_chain(cluster, size, dest);
    }
    return 0;
}

// --- the screen: a VBE mode with a linear framebuffer of 32-bit pixels -------

#define VBE_INFO  0x7000 // 512 bytes
#define MODE_INFO 0x7400 // 256 bytes

static void vbe_init() {
    // Get VBE's information
    uint8_t *vbe_info = (uint8_t *)VBE_INFO;
    memcpy_(vbe_info, "VBE2", 4);
    struct bios_regs regs = {.eax = 0x4f00, .edi = VBE_INFO};
    bios_call(0x10, &regs);
    if ((regs.eax & 0xffff) != 0x004f || !mem_equal(vbe_info, "VESA", 4)) {
        printf("stage2: no VBE\n");
        return;
    }

    // Pick the best mode in its list
    uint32_t far_ptr = *(uint32_t *)(vbe_info + 14);
    uint16_t *mode_list =
        (uint16_t *)(uintptr_t)(((far_ptr >> 16) << 4) + (far_ptr & 0xffff));
    int best_index = -1, best_score = -1;
    uint16_t modes[256];
    int mode_count = 0;
    for (; *mode_list != 0xffff && mode_count < 256; mode_list++) {
        modes[mode_count++] = *mode_list;
    }
    for (int i = 0; i < mode_count; i++) {
        // Get that mode's information
        struct bios_regs mode_regs = {
            .eax = 0x4f01, .ecx = modes[i], .edi = MODE_INFO};
        bios_call(0x10, &mode_regs);
        const uint8_t *mode_info = (uint8_t *)MODE_INFO;
        uint16_t attr = *(uint16_t *)mode_info;
        uint16_t width = *(uint16_t *)(mode_info + 18);
        uint16_t height = *(uint16_t *)(mode_info + 20);
        if ((mode_regs.eax & 0xffff) != 0x004f || (attr & 0x91) != 0x91 ||
            mode_info[25] != 32 || mode_info[27] != 6) {
            // supported, graphics, linear; 32 bits a pixel, direct colour
            continue;
        }
        int score = width == 1024 && height == 768  ? 3
                    : width == 800 && height == 600 ? 2
                    : width <= 1280                 ? 1
                                                    : 0;
        if (score > best_score) {
            best_index = i, best_score = score;
        }
    }
    if (best_index < 0) {
        printf("stage2: no suitable VBE mode\n");
        return;
    }
    struct bios_regs mode_regs = {
        .eax = 0x4f01, .ecx = modes[best_index], .edi = MODE_INFO};
    bios_call(0x10, &mode_regs);
    const uint8_t *mode_info = (uint8_t *)MODE_INFO;
    uint16_t width = *(uint16_t *)(mode_info + 18),
             height = *(uint16_t *)(mode_info + 20);
    uint16_t pitch = *(uint16_t *)(mode_info + 16);
    uint32_t base = *(uint32_t *)(mode_info + 40);
    printf("stage2: VBE mode %dx%d, pitch=%d, base=%x\n", width, height, pitch,
           base);

    // Set it, linear
    struct bios_regs set_regs = {.eax = 0x4f02,
                                 .ebx = modes[best_index] | 0x4000u};
    bios_call(0x10, &set_regs);
    if ((set_regs.eax & 0xffff) != 0x004f) {
        printf("stage2: failed to set VBE mode\n");
        return;
    }

    // Hand the framebuffer to the kernel
    text_screen = false;
    // red's field position: 16 is BGR in memory, 0 is RGB
    int red_shift = mode_info[32];
    boot_info.framebuffer =
        (struct framebuffer){.base = base,
                             .size = (size_t)pitch * height,
                             .width = width,
                             .height = height,
                             .pixels_per_scanline = pitch / 4,
                             .pixel_format = red_shift == 16 ? 1 : 0};
    ranges[range_count++] = (struct mem_range){base, (size_t)pitch * height};
}

// --- ACPI's root: in the EBDA's first KiB, or the BIOS area ------------------

static uintptr_t find_rsdp() {
    uintptr_t ebda = (uintptr_t)(*(uint16_t *)0x40e) << 4;
    uintptr_t search_areas[][2] = {{ebda, ebda + 1024}, {0xe0000, 0x100000}};
    for (int i = 0; i < 2; i++) {
        for (uintptr_t addr = search_areas[i][0];
             addr && addr < search_areas[i][1]; addr += 16) {
            if (mem_equal((void *)addr, "RSD PTR ", 8)) {
                return addr;
            }
        }
    }
    return 0;
}

// --- to the kernel -----------------------------------------------------------

void stage2_main(uint8_t boot_drive) {
    // Start serial output first
    drive = boot_drive;
    serial_init();
    printf_putc = putc_serial_and_screen;
    printf("stage2: from disk %x\n", drive);

    // Get the memory map from the BIOS
    e820_read();

    // Find the ESP
    fat_init(find_esp());

    // Load kernel.elf
    uint64_t kernel_file_size = fat_read_file(
        "KERNEL  ELF", (uint8_t *)FILE_BUF, INITRD_BASE - FILE_BUF);
    if (!kernel_file_size) {
        die("failed to load KERNEL.ELF");
    }

    // Read cmdline.txt, one line
    fat_read_file("CMDLINE TXT", (uint8_t *)cmdline, sizeof cmdline - 1);
    for (size_t i = 0; i < sizeof cmdline; i++) {
        if (cmdline[i] == '\n' || cmdline[i] == '\r') {
            cmdline[i] = 0;
        }
    }

    // Place the kernel
    void *kernel_entry;
    elf64_scan((void *)FILE_BUF, &kernel_entry, &kernel_phys_base,
               &kernel_virt_base, &kernel_size);
    kernel_phys_base = KERNEL_BASE;
    if (!is_usable_range(KERNEL_BASE, kernel_size) ||
        !is_usable_range(FILE_BUF, kernel_file_size)) {
        die("not enough memory for kernel");
    }
    elf64_load((void *)FILE_BUF, kernel_phys_base);
    printf("stage2: kernel loaded, %u bytes\n", (unsigned)kernel_file_size);

    // Load initrd.img after it, if there is room
    // for initrd.img: from 128 MiB to the end of that memory
    uint64_t initrd_max_size = 0;
    for (int i = 0; i < e820_count; i++) {
        if (e820_entries[i].type == 1 && INITRD_BASE >= e820_entries[i].base &&
            INITRD_BASE < e820_entries[i].base + e820_entries[i].size) {
            initrd_max_size =
                e820_entries[i].base + e820_entries[i].size - INITRD_BASE;
        }
    }
    if (initrd_max_size &&
        (initrd_size = fat_read_file("INITRD  IMG", (uint8_t *)INITRD_BASE,
                                     initrd_max_size)) != 0) {
        printf("stage2: initrd.img loaded, %u bytes\n", (unsigned)initrd_size);
    }

    // Set up the screen
    vbe_init();

    // Fill in boot_info for the kernel
    build_memmap();
    boot_info.memmap = memmap;
    boot_info.memmap_count = memmap_count;
    boot_info.kernel_phys_base = kernel_phys_base;
    boot_info.kernel_virt_base = kernel_virt_base;
    boot_info.kernel_size = kernel_size;
    boot_info.acpi_rsdp = find_rsdp();
    boot_info.initrd_base = initrd_size ? INITRD_BASE : 0;
    boot_info.initrd_size = initrd_size;
    memcpy_(boot_info.cmdline, cmdline, sizeof cmdline);

    // Build the page tables, then jump to the kernel
    paging_pool = (struct page_pool){
        .base = POOL_BASE, .size = POOL_PAGES * 4096, .used = 0};
    uint64_t pml4 =
        paging_init(&paging_pool, ranges, range_count, kernel_phys_base,
                    kernel_virt_base, kernel_size);
    if (!pml4) {
        die("paging init failed");
    }
    __asm__ __volatile__("mov cr3, %0" ::"r"(pml4) : "memory");
    ((void (*)(struct boot_info *))kernel_entry)(&boot_info);
    die("kernel returned");
}
