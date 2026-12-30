#pragma once

#include <stddef.h>
#include <stdint.h>

#include <boot_info.h>

#define PAGE_SIZE 0x1000ULL

// An address moved to a page boundary: down to the start of its page, or up to
// the next one.
static inline uint64_t page_round_down(uint64_t addr) {
    return addr & ~(PAGE_SIZE - 1);
}
static inline uint64_t page_round_up(uint64_t addr) {
    return page_round_down(addr + PAGE_SIZE - 1);
}

// What is known of each physical page.
struct page {
    uint32_t refs;       // who holds it: allocated pages start at 1
    uint16_t slab_class; // the heap's size class + 1; 0 if no slab
    uint16_t used_count; // a slab's objects handed out
    void *free_objects;  // a slab's free objects
    struct page *next;   // a slab's class list of those with room
};

void pmm_init(const struct memmap_entry *memmap, size_t count);
uintptr_t pmm_alloc_page();       // zeroed
uintptr_t pmm_alloc_page_dirty(); // as it was
void pmm_free_page(uintptr_t paddr);
size_t pmm_count_free_pages();
size_t pmm_count_total_pages();
struct page *pmm_get_page(uintptr_t paddr); // null past the last page
// Sharing a page: one more holder, or one fewer, the last freeing it.
void pmm_ref_page(uintptr_t paddr);
void pmm_unref_page(uintptr_t paddr);
uint32_t pmm_get_page_refs(uintptr_t paddr);
