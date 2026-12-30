#include <stddef.h>
#include <stdint.h>

#include <boot_info.h>
#include <memset.h>
#include <spinlock.h>

#include "pmap.h"
#include "pmm.h"

// Physical pages: a free list, and a record for every page there is, from 0 to
// the highest usable one, which the heap's slabs and page sharing keep their
// counts in.

static struct spinlock pmm_lock = {.name = "pmm"};

static uintptr_t free_list;
static uint64_t free_page_count;
static uint64_t total_page_count;
static uintptr_t page_records; // the records, in pages of their own
// how many: the highest usable page's number, plus one
static uint64_t page_count;

// A free page holds the next one's address in its first word.
static void push_free_page(uintptr_t paddr) {
    *(uintptr_t *)phys_to_virt(paddr) = free_list;
    free_list = paddr;
}

static uintptr_t pop_free_page() {
    uintptr_t paddr = free_list;
    if (paddr) {
        free_list = *(uintptr_t *)phys_to_virt(paddr);
    }
    return paddr;
}

// The whole pages of a map entry: its ends, rounded inwards.
static uintptr_t get_first_page(const struct memmap_entry *entry) {
    return page_round_up(entry->base);
}

static uintptr_t get_end_page(const struct memmap_entry *entry) {
    return page_round_down(entry->base + entry->size);
}

struct page *pmm_get_page(uintptr_t paddr) {
    uint64_t pfn = paddr / PAGE_SIZE;
    return pfn < page_count ? (struct page *)phys_to_virt(page_records) + pfn
                            : nullptr;
}

void pmm_init(const struct memmap_entry *memmap, size_t count) {
    free_list = 0;
    free_page_count = 0;
    total_page_count = 0;

    // Count the pages
    for (size_t i = 0; i < count; i++) {
        uint64_t end = get_end_page(&memmap[i]) / PAGE_SIZE;
        if (memmap[i].type == MEM_USABLE && end > page_count) {
            page_count = end;
        }
    }

    // Find a place for the records, where all fit at once
    size_t records_size = page_round_up(page_count * sizeof(struct page));
    uintptr_t records_start = 0, records_end = 0;
    for (size_t i = 0; i < count && !page_records; i++) {
        uintptr_t start = get_first_page(&memmap[i]),
                  end = get_end_page(&memmap[i]);
        if (memmap[i].type == MEM_USABLE && start && end > start &&
            end - start >= records_size) {
            page_records = start;
            records_start = start;
            records_end = start + records_size;
        }
    }
    memset(phys_to_virt(page_records), 0, records_size);

    // Put every usable page on the free list
    for (size_t i = 0; i < count; i++) {
        if (memmap[i].type != MEM_USABLE) {
            continue;
        }
        uintptr_t end = get_end_page(&memmap[i]);
        for (uintptr_t paddr = get_first_page(&memmap[i]); paddr < end;
             paddr += PAGE_SIZE) {
            // Never hand out the null page, nor the records' own
            bool is_record = paddr >= records_start && paddr < records_end;
            if (paddr == 0 || is_record) {
                continue;
            }
            push_free_page(paddr);
            free_page_count++;
            total_page_count++;
        }
    }
}

// A page, not zeroed: for those that fill it all themselves.
uintptr_t pmm_alloc_page_dirty() {
    uint64_t flags = spin_lock_irqsave(&pmm_lock);
    uintptr_t paddr = pop_free_page();
    if (paddr) {
        free_page_count--;
        *pmm_get_page(paddr) = (struct page){.refs = 1};
    }
    spin_unlock_irqrestore(&pmm_lock, flags);
    return paddr;
}

uintptr_t pmm_alloc_page() {
    uintptr_t paddr = pmm_alloc_page_dirty();
    if (paddr) {
        memset(phys_to_virt(paddr), 0, PAGE_SIZE);
    }
    return paddr;
}

void pmm_free_page(uintptr_t paddr) {
    struct page *page = pmm_get_page(paddr);
    if (page) {
        *page = (struct page){0};
    }
    uint64_t flags = spin_lock_irqsave(&pmm_lock);
    push_free_page(paddr);
    free_page_count++;
    spin_unlock_irqrestore(&pmm_lock, flags);
}

size_t pmm_count_free_pages() { return free_page_count; }
size_t pmm_count_total_pages() { return total_page_count; }

void pmm_ref_page(uintptr_t paddr) {
    struct page *page = pmm_get_page(paddr);
    if (page) {
        __atomic_add_fetch(&page->refs, 1, __ATOMIC_RELAXED);
    }
}

void pmm_unref_page(uintptr_t paddr) {
    struct page *page = pmm_get_page(paddr);
    if (!page || __atomic_sub_fetch(&page->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        pmm_free_page(paddr);
    }
}

uint32_t pmm_get_page_refs(uintptr_t paddr) {
    struct page *page = pmm_get_page(paddr);
    return page ? __atomic_load_n(&page->refs, __ATOMIC_RELAXED) : 1;
}
