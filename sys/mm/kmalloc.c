#include <stddef.h>
#include <stdint.h>

#include <kmalloc.h>
#include <spinlock.h>

#include "pmap.h"
#include "pmm.h"

// The kernel heap. Up to 2 KiB, size classes of powers of two, each in slabs of
// a page from the direct map, the page's record saying which: no search for one
// that fits. Bigger ones get pages of their own in an arena, a header before
// them saying how many.

#define KHEAP_BASE  0xFFFF'FFFF'C000'0000ULL
#define KHEAP_LIMIT 0xFFFF'FFFF'E000'0000ULL // 512 MiB arena ceiling
#define MIN_SHIFT   4                        // 16 bytes
#define CLASS_COUNT 8                        // 16 .. 2048
#define SMALL_MAX   (1u << (MIN_SHIFT + CLASS_COUNT - 1))
#define HEADER_SIZE 16 // a big one's header: its pages, and room to align

static struct spinlock kmalloc_lock = {.name = "kmalloc"};
static struct page *partial_slabs[CLASS_COUNT]; // slabs with room, each class's
static int empty_count[CLASS_COUNT]; // slabs wholly free, kept: one per class

struct range {
    uintptr_t start, page_count;
    struct range *next;
};

static struct range *free_ranges; // the arena's, by address
static uintptr_t arena_end = KHEAP_BASE;

static int get_class(size_t size) {
    int size_class = 0;
    while ((1u << (MIN_SHIFT + size_class)) < size) {
        size_class++;
    }
    return size_class;
}

static uintptr_t get_page_paddr(const struct page *page) {
    return (uintptr_t)(page - pmm_get_page(0)) * PAGE_SIZE;
}

// The arena's addresses are the big ones'; the small ones' are in the direct
// map.
static bool is_big(const void *ptr) {
    return (uintptr_t)ptr >= KHEAP_BASE && (uintptr_t)ptr < KHEAP_LIMIT;
}

// A slab: the page's objects chained through their first word.
static struct page *make_slab(int size_class) {
    // Get a page
    uintptr_t paddr = pmm_alloc_page_dirty();
    if (!paddr) {
        return nullptr;
    }

    // Cut it into objects, on a free list
    struct page *page = pmm_get_page(paddr);
    size_t object_size = 1u << (MIN_SHIFT + size_class);
    uint8_t *mem = phys_to_virt(paddr);
    void *head = nullptr;
    for (size_t offset = PAGE_SIZE; offset >= object_size;
         offset -= object_size) {
        void **obj = (void **)(mem + offset - object_size);
        *obj = head;
        head = obj;
    }

    // Fill in its record
    *page = (struct page){
        .refs = 1, .slab_class = size_class + 1, .free_objects = head};
    return page;
}

static void *small_alloc(int size_class) {
    // Find a slab with room, a new one if none
    struct page *page = partial_slabs[size_class];
    if (!page) {
        page = make_slab(size_class);
        if (!page) {
            return nullptr;
        }
        page->next = nullptr;
        partial_slabs[size_class] = page;
    } else if (!page->used_count) {
        empty_count[size_class]--;
    }

    // Take an object off its list
    void **obj = page->free_objects;
    page->free_objects = *obj;
    page->used_count++;
    if (!page->free_objects) {
        // full: off the list until something comes back
        partial_slabs[size_class] = page->next;
    }
    return obj;
}

static void small_free(void *ptr) {
    // Put it back on its slab's list
    struct page *page = pmm_get_page(kvirt_to_phys(ptr));
    int size_class = page->slab_class - 1;
    void **obj = ptr;
    bool full = !page->free_objects;
    *obj = page->free_objects;
    page->free_objects = obj;
    page->used_count--;

    // Full until now: put it on the partial list again
    if (full) {
        page->next = partial_slabs[size_class];
        partial_slabs[size_class] = page;
    }

    // Still in use: done. Empty now: keep one such slab, for the next
    if (page->used_count) {
        return;
    }
    if (empty_count[size_class] == 0) {
        empty_count[size_class]++;
        return;
    }

    // Else take it off the list; give it back to pmm
    for (struct page **link = &partial_slabs[size_class]; *link;
         link = &(*link)->next) {
        if (*link == page) {
            *link = page->next;
            break;
        }
    }
    pmm_free_page(get_page_paddr(page));
}

// Whether a range of pages from start ends where next begins.
static bool is_followed_by(uintptr_t start, uintptr_t page_count,
                           const struct range *next) {
    return next && start + page_count * PAGE_SIZE == next->start;
}

// Pages in the arena: from a free range, or its end.
static uintptr_t take_range(uintptr_t page_count) {
    // Find a free range big enough
    for (struct range **link = &free_ranges; *link; link = &(*link)->next) {
        struct range *range = *link;
        if (range->page_count >= page_count) {
            uintptr_t start = range->start;
            range->start += page_count * PAGE_SIZE;
            range->page_count -= page_count;
            if (!range->page_count) {
                *link = range->next;
                small_free(range);
            }
            return start;
        }
    }

    // Else take it from the arena's end
    if (page_count > (KHEAP_LIMIT - arena_end) / PAGE_SIZE) {
        return 0;
    }
    uintptr_t start = arena_end;
    arena_end += page_count * PAGE_SIZE;
    return start;
}

static void give_range(uintptr_t start, uintptr_t page_count) {
    // Find where it goes, in order
    struct range **link = &free_ranges, *prev = nullptr;
    while (*link && (*link)->start < start) {
        prev = *link;
        link = &prev->next;
    }
    struct range *next = *link;

    // Join the previous one, and the next too if it filled the gap
    if (prev && prev->start + prev->page_count * PAGE_SIZE == start) {
        prev->page_count += page_count;
        if (is_followed_by(prev->start, prev->page_count, next)) {
            prev->page_count += next->page_count;
            prev->next = next->next;
            small_free(next);
        }
        return;
    }

    // Join the next one
    if (is_followed_by(start, page_count, next)) {
        next->start = start;
        next->page_count += page_count;
        return;
    }

    // Make a record of its own
    struct range *range = small_alloc(get_class(sizeof *range));
    if (!range) {
        return; // the range is lost to the arena, which is large
    }
    *range = (struct range){start, page_count, next};
    *link = range;
}

static void unmap_and_free_page(uintptr_t vaddr) {
    pmm_free_page(kvirt_to_phys((void *)vaddr));
    pmap_remove_kernel(vaddr);
}

static void *big_alloc(size_t size) {
    // Refuse more than the arena holds
    if (size > KHEAP_LIMIT - KHEAP_BASE) {
        return nullptr;
    }

    // Get address space for it
    uintptr_t page_count = page_round_up(size + HEADER_SIZE) / PAGE_SIZE;
    uintptr_t vaddr = take_range(page_count);
    if (!vaddr) {
        return nullptr;
    }

    // Map a page for each; undo all on failure
    for (uintptr_t i = 0; i < page_count; i++) {
        uintptr_t paddr = pmm_alloc_page_dirty();
        if (!paddr || pmap_enter_kernel(vaddr + i * PAGE_SIZE, paddr,
                                        PMAP_PRESENT | PMAP_WRITE) != 0) {
            if (paddr) {
                pmm_free_page(paddr);
            }
            while (i--) {
                unmap_and_free_page(vaddr + i * PAGE_SIZE);
            }
            give_range(vaddr, page_count);
            return nullptr;
        }
    }

    // Put the size in front
    *(uintptr_t *)vaddr = page_count;
    return (void *)(vaddr + HEADER_SIZE);
}

static void big_free(void *ptr) {
    uintptr_t vaddr = (uintptr_t)ptr - HEADER_SIZE,
              page_count = *(uintptr_t *)vaddr;
    for (uintptr_t i = 0; i < page_count; i++) {
        unmap_and_free_page(vaddr + i * PAGE_SIZE);
    }
    give_range(vaddr, page_count);
}

void *kmalloc(size_t size) {
    if (size == 0) {
        return nullptr;
    }
    uint64_t flags = spin_lock_irqsave(&kmalloc_lock);
    void *ptr =
        size <= SMALL_MAX ? small_alloc(get_class(size)) : big_alloc(size);
    spin_unlock_irqrestore(&kmalloc_lock, flags);
    return ptr;
}

void kfree(void *ptr) {
    if (!ptr) {
        return;
    }
    uint64_t flags = spin_lock_irqsave(&kmalloc_lock);
    if (is_big(ptr)) {
        big_free(ptr);
    } else {
        small_free(ptr);
    }
    spin_unlock_irqrestore(&kmalloc_lock, flags);
}
