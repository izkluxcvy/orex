#pragma once

#include <stddef.h>
#include <stdint.h>

struct mem_range {
    uintptr_t base;
    size_t size;
};

struct page_pool {
    uintptr_t base;
    size_t size;
    size_t used;
};

// The tables a kernel starts on, from the pool: the ranges as they are, and the
// kernel at its virtual address; the PML4's address, or 0 if the pool ran out.
uint64_t paging_init(struct page_pool *pool, const struct mem_range *ranges,
                     size_t range_count, uint64_t kernel_phys_base,
                     uint64_t kernel_virt_base, uint64_t kernel_size);
