#pragma once

#include <stddef.h>
#include <stdint.h>

#include <boot_info.h>

#define PMAP_PRESENT 0x001ULL
#define PMAP_WRITE   0x002ULL
#define PMAP_USER    0x004ULL
#define PMAP_PWT     0x008ULL // write-through
#define PMAP_PCD     0x010ULL // cache disable; required for MMIO
#define PMAP_HUGE    0x080ULL
#define PMAP_SHARED  0x200ULL // software bit: a vobj owns the page
#define PMAP_ADDR    0x000F'FFFF'FFFF'F000ULL
#define PMAP_NX      (1ULL << 63) // only once EFER.NXE is on

// Lower half is user space; the upper half is shared by every pmap. The last
// page below the hole is left out: a syscall at its very end would return to an
// address iretq faults on.
#define USER_BASE      0x0000'0000'0000'1000ULL
#define USER_TOP       0x0000'7FFF'FFFF'F000ULL
#define USER_STACK_TOP USER_TOP

#define DMAP_BASE  0xFFFF'8000'0000'0000ULL // all of physical memory
#define DMAP_LIMIT 0xFFFF'C000'0000'0000ULL

struct pmap {
    uintptr_t pml4;         // physical
    volatile long resident; // user pages mapped
};

extern struct pmap kernel_pmap;
extern uintptr_t dmap_offset; // 0 until pmap_bootstrap() switches over

static inline void *phys_to_virt(uintptr_t paddr) {
    return (void *)(paddr + dmap_offset);
}

void pmap_bootstrap(const struct boot_info *boot_info);

struct pmap *pmap_create();
void pmap_destroy(struct pmap *pmap); // must not be active
void pmap_clear_user(struct pmap *pmap);
int pmap_copy_user(struct pmap *dest, struct pmap *src);
void pmap_activate(struct pmap *pmap); // interrupts off

int pmap_enter(struct pmap *pmap, uintptr_t vaddr, uintptr_t paddr,
               uint64_t flags);
uint64_t pmap_get_entry(struct pmap *pmap, uintptr_t vaddr); // 0 if unmapped
uint64_t pmap_remove(struct pmap *pmap, uintptr_t vaddr);    // the old entry
void pmap_protect(struct pmap *pmap, uintptr_t vaddr, uint64_t flags);

uint64_t pmap_get_user_flags(bool write, bool exec);

int pmap_enter_kernel(uintptr_t vaddr, uintptr_t paddr, uint64_t flags);
void pmap_remove_kernel(uintptr_t vaddr);

uintptr_t kvirt_to_phys(const void *vaddr);
void *kmap_mmio(uintptr_t paddr, size_t len);

// Checks against the active address space.
bool pmap_is_user_accessible(uintptr_t vaddr, size_t len, bool write);
