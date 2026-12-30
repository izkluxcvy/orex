#include <stddef.h>
#include <stdint.h>

#include <boot_info.h>
#include <kmalloc.h>

#include "../../mm/pmm.h"
#include "cpufunc.h"
#include "irq.h"
#include "msr.h"
#include "pmap.h"

#define ENTRIES      512
#define KERNEL_HALF  256 // first PML4 slot of the shared upper half
#define PAGE_SIZE_2M 0x200000ULL

#define EFER_NXE (1ULL << 11)
#define CR0_WP   (1ULL << 16)

struct pmap kernel_pmap;
uintptr_t dmap_offset; // what phys_to_virt() adds: 0 on the loader's tables
static uint64_t nx_bit;

static inline uint64_t read_cr3() {
    uint64_t cr3;
    __asm__ __volatile__("mov %0, cr3" : "=r"(cr3));
    return cr3;
}

static inline void write_cr3(uint64_t cr3) {
    __asm__ __volatile__("mov cr3, %0" : : "r"(cr3) : "memory");
}

static inline void invlpg(uintptr_t vaddr) {
    __asm__ __volatile__("invlpg [%0]" : : "r"(vaddr) : "memory");
}

static inline uint64_t *get_table(uint64_t entry) {
    return phys_to_virt(entry & PMAP_ADDR);
}

static inline unsigned get_index(uintptr_t vaddr, int shift) {
    return (vaddr >> shift) & 0x1ff;
}

static uint64_t *get_next_table(uint64_t *table, unsigned index,
                                uint64_t user) {
    if (!(table[index] & PMAP_PRESENT)) {
        uintptr_t page = pmm_alloc_page();
        if (!page) {
            return nullptr;
        }
        table[index] = page | PMAP_PRESENT | PMAP_WRITE;
    } else if (table[index] & PMAP_HUGE) {
        return nullptr; // splitting a 2M page is not supported
    }
    table[index] |= user; // U/S is checked at every level
    return get_table(table[index]);
}

// Leaf 4K entry, or null if a level is missing or a large page.
static uint64_t *find_entry(uintptr_t pml4, uintptr_t vaddr) {
    uint64_t *table = phys_to_virt(pml4);
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t entry = table[get_index(vaddr, shift)];
        if (!(entry & PMAP_PRESENT) || (entry & PMAP_HUGE)) {
            return nullptr;
        }
        table = get_table(entry);
    }
    return &table[get_index(vaddr, 12)];
}

int pmap_enter(struct pmap *pmap, uintptr_t vaddr, uintptr_t paddr,
               uint64_t flags) {
    // Walk down to the last table
    uint64_t user = flags & PMAP_USER;
    uint64_t *table = phys_to_virt(pmap->pml4);

    for (int shift = 39; shift > 12; shift -= 9) {
        table = get_next_table(table, get_index(vaddr, shift), user);
        if (!table) {
            return -1;
        }
    }

    // Write the entry; drop the old one from the TLB
    uint64_t *pte = &table[get_index(vaddr, 12)];
    uint64_t old = *pte;
    *pte = (paddr & PMAP_ADDR) | flags | PMAP_PRESENT;
    if (user && !(old & PMAP_PRESENT)) {
        __atomic_add_fetch(&pmap->resident, 1, __ATOMIC_RELAXED);
    }
    invlpg(vaddr);
    return 0;
}

uint64_t pmap_get_entry(struct pmap *pmap, uintptr_t vaddr) {
    uint64_t *pte = find_entry(pmap->pml4, vaddr);
    return pte ? *pte : 0;
}

uint64_t pmap_remove(struct pmap *pmap, uintptr_t vaddr) {
    uint64_t *pte = find_entry(pmap->pml4, vaddr);
    uint64_t old = pte ? *pte : 0;
    if (old & PMAP_PRESENT) {
        *pte = 0;
        if (old & PMAP_USER) {
            __atomic_sub_fetch(&pmap->resident, 1, __ATOMIC_RELAXED);
        }
        invlpg(vaddr);
    }
    return old;
}

void pmap_protect(struct pmap *pmap, uintptr_t vaddr, uint64_t flags) {
    uint64_t *pte = find_entry(pmap->pml4, vaddr);
    if (pte && (*pte & PMAP_PRESENT)) {
        if (!(*pte & PMAP_SHARED) && pmm_get_page_refs(*pte & PMAP_ADDR) > 1) {
            // still copy-on-write: the fault that writes copies it
            flags &= ~PMAP_WRITE;
        }
        *pte = (*pte & (PMAP_ADDR | PMAP_SHARED)) | flags | PMAP_PRESENT;
        invlpg(vaddr);
    }
}

uint64_t pmap_get_user_flags(bool write, bool exec) {
    return PMAP_USER | (write ? PMAP_WRITE : 0) | (exec ? 0 : nx_bit);
}

int pmap_enter_kernel(uintptr_t vaddr, uintptr_t paddr, uint64_t flags) {
    return pmap_enter(&kernel_pmap, vaddr, paddr, flags);
}

void pmap_remove_kernel(uintptr_t vaddr) {
    uint64_t *pte = find_entry(kernel_pmap.pml4, vaddr);
    if (pte) {
        *pte = 0;
        invlpg(vaddr);
    }
}

// Kernel memory's physical address, for a device: by the direct map, else the
// tables; 0 if none.
uintptr_t kvirt_to_phys(const void *ptr) {
    uintptr_t vaddr = (uintptr_t)ptr;
    if (vaddr >= DMAP_BASE && vaddr < DMAP_LIMIT) {
        return vaddr - DMAP_BASE;
    }
    uint64_t *pte = find_entry(kernel_pmap.pml4, vaddr);
    return pte && (*pte & PMAP_PRESENT)
               ? (*pte & PMAP_ADDR) | (vaddr & (PAGE_SIZE - 1))
               : 0;
}

// Device registers, uncached, in a window of their own; mapped at start and
// never taken back.
#define MMIO_VBASE  0xFFFF'FFFF'E010'0000ULL // above the APICs'
#define MMIO_VLIMIT 0xFFFF'FFFF'F000'0000ULL
static uintptr_t mmio_next = MMIO_VBASE;

void *kmap_mmio(uintptr_t paddr, size_t len) {
    uintptr_t first = page_round_down(paddr);
    size_t size = page_round_up(paddr + len) - first;
    if (!len || mmio_next + size > MMIO_VLIMIT) {
        return nullptr;
    }
    uintptr_t vaddr = mmio_next;
    for (uintptr_t offset = 0; offset < size; offset += PAGE_SIZE) {
        if (pmap_enter_kernel(vaddr + offset, first + offset,
                              PMAP_WRITE | PMAP_PCD) != 0) {
            return nullptr;
        }
    }
    mmio_next += size;
    return (void *)(vaddr + (paddr - first));
}

bool pmap_is_user_accessible(uintptr_t vaddr, size_t len, bool write) {
    if (vaddr < USER_BASE || vaddr >= USER_TOP || len > USER_TOP - vaddr) {
        return false;
    }

    uintptr_t pml4 = read_cr3() & PMAP_ADDR;
    uint64_t needed_bits = PMAP_PRESENT | PMAP_USER | (write ? PMAP_WRITE : 0);
    for (uintptr_t page = page_round_down(vaddr); page < vaddr + len;
         page += PAGE_SIZE) {
        uint64_t *pte = find_entry(pml4, page);
        if (!pte || (*pte & needed_bits) != needed_bits) {
            return false;
        }
    }
    return true;
}

static void map_2mb(uint64_t *pml4, uintptr_t vaddr, uintptr_t paddr) {
    uint64_t *pdpt = get_next_table(pml4, get_index(vaddr, 39), 0);
    uint64_t *pd =
        pdpt ? get_next_table(pdpt, get_index(vaddr, 30), 0) : nullptr;
    if (pd) {
        pd[get_index(vaddr, 21)] =
            paddr | PMAP_PRESENT | PMAP_WRITE | PMAP_HUGE;
    }
}

static void map_direct_range(uint64_t *pml4, uintptr_t base, size_t size) {
    uintptr_t end = (base + size + PAGE_SIZE_2M - 1) & ~(PAGE_SIZE_2M - 1);
    for (uintptr_t paddr = base & ~(PAGE_SIZE_2M - 1); paddr < end;
         paddr += PAGE_SIZE_2M) {
        map_2mb(pml4, DMAP_BASE + paddr, paddr);
    }
}

static void enable_nx() {
    if (cpuid(0x8000'0000).eax >= 0x8000'0001 &&
        (cpuid(0x8000'0001).edx & (1u << 20))) {
        wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_NXE);
        nx_bit = PMAP_NX;
    }
}

// Read-only means read-only for the kernel too: what it writes for a program is
// checked.
static void enable_wp() {
    uint64_t cr0;
    __asm__ __volatile__("mov %0, cr0" : "=r"(cr0));
    __asm__ __volatile__("mov cr0, %0" : : "r"(cr0 | CR0_WP));
}

void pmap_bootstrap(const struct boot_info *boot_info) {
    // Turn on the protection bits
    enable_nx();
    enable_wp();

    // Get the loader's PML4
    uint64_t *loader_pml4 = phys_to_virt(read_cr3() & PMAP_ADDR);

    // Make a new PML4
    uintptr_t pml4_paddr = pmm_alloc_page();
    uint64_t *pml4 = phys_to_virt(pml4_paddr);

    // Fill the upper half ahead; copy the loader's entry 511
    for (unsigned i = KERNEL_HALF; i < ENTRIES - 1; i++) {
        pml4[i] = pmm_alloc_page() | PMAP_PRESENT | PMAP_WRITE;
    }
    pml4[ENTRIES - 1] = loader_pml4[ENTRIES - 1];

    // Build the direct map
    for (size_t i = 0; i < boot_info->memmap_count; i++) {
        map_direct_range(pml4, boot_info->memmap[i].base,
                         boot_info->memmap[i].size);
    }
    map_direct_range(pml4, boot_info->framebuffer.base,
                     boot_info->framebuffer.size);

    // Switch to it
    kernel_pmap.pml4 = pml4_paddr;
    dmap_offset = DMAP_BASE;
    write_cr3(pml4_paddr);
}

struct pmap *pmap_create() {
    struct pmap *pmap = kmalloc(sizeof(*pmap));
    if (!pmap) {
        return nullptr;
    }
    pmap->pml4 = pmm_alloc_page();
    pmap->resident = 0;
    if (!pmap->pml4) {
        kfree(pmap);
        return nullptr;
    }

    uint64_t *new_pml4 = phys_to_virt(pmap->pml4);
    uint64_t *kernel_pml4 = phys_to_virt(kernel_pmap.pml4);
    for (unsigned i = KERNEL_HALF; i < ENTRIES; i++) {
        new_pml4[i] = kernel_pml4[i];
    }
    return pmap;
}

// Give back the user pages under a table, and the tables below it, by calling
// itself for each of those. shift says the level, as get_index takes it.
static void free_user_pages(uint64_t *table, int shift) {
    // The PML4's lower half is the user's
    uint64_t *end = table + (shift == 39 ? KERNEL_HALF : ENTRIES);
    for (uint64_t *entry = table; entry < end; entry++) {
        if (!(*entry & PMAP_PRESENT)) {
            continue;
        }
        if (shift > 12) {
            free_user_pages(get_table(*entry), shift - 9);
            pmm_free_page(*entry & PMAP_ADDR);
            *entry = 0;
        } else if (!(*entry & PMAP_SHARED)) {
            pmm_unref_page(*entry & PMAP_ADDR);
        }
    }
}

void pmap_clear_user(struct pmap *pmap) {
    free_user_pages(phys_to_virt(pmap->pml4), 39);
    pmap->resident = 0;
    uint64_t flags = irq_save();
    if ((read_cr3() & PMAP_ADDR) == pmap->pml4) {
        write_cr3(pmap->pml4); // flush stale translations
    }
    irq_restore(flags);
}

void pmap_destroy(struct pmap *pmap) {
    pmap_clear_user(pmap);
    pmm_free_page(pmap->pml4);
    kfree(pmap);
}

// A private page shared, read-only both sides, until one writes: copy on write.
static int copy_page_entry(struct pmap *dest, uint64_t *pte, uintptr_t vaddr) {
    if (*pte & PMAP_SHARED) { // the child sees the very same page
        uint64_t flags = *pte & ~PMAP_ADDR;
        return pmap_enter(dest, vaddr, *pte & PMAP_ADDR, flags);
    }
    *pte &= ~PMAP_WRITE;
    if (pmap_enter(dest, vaddr, *pte & PMAP_ADDR, *pte & ~PMAP_ADDR) != 0) {
        return -1;
    }
    pmm_ref_page(*pte & PMAP_ADDR);
    return 0;
}

// As free_user_pages, for the pages from vaddr on.
static int copy_user_pages(struct pmap *dest, uint64_t *table, int shift,
                           uintptr_t vaddr) {
    uint64_t *end = table + (shift == 39 ? KERNEL_HALF : ENTRIES);
    for (uint64_t *entry = table; entry < end;
         entry++, vaddr += 1ULL << shift) {
        if (!(*entry & PMAP_PRESENT)) {
            continue;
        }
        int err = 0;
        if (shift > 12) {
            err = copy_user_pages(dest, get_table(*entry), shift - 9, vaddr);
        } else {
            err = copy_page_entry(dest, entry, vaddr);
        }
        if (err) {
            return err;
        }
    }
    return 0;
}

int pmap_copy_user(struct pmap *dest, struct pmap *src) {
    int err = copy_user_pages(dest, phys_to_virt(src->pml4), 39, 0);
    uint64_t flags = irq_save();
    if ((read_cr3() & PMAP_ADDR) == src->pml4) {
        write_cr3(src->pml4); // its writable entries are read-only now
    }
    irq_restore(flags);
    return err;
}

void pmap_activate(struct pmap *pmap) {
    if ((read_cr3() & PMAP_ADDR) != pmap->pml4) {
        write_cr3(pmap->pml4);
    }
}
