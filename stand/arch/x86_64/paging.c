#include <stdint.h>

#include <paging.h>

#define PAGE_SIZE_4K 0x1000ULL
#define PAGE_SIZE_2M 0x200000ULL

#define PTE_PRESENT   0x001ULL
#define PTE_WRITE     0x002ULL
#define PTE_HUGE      0x080ULL
#define PTE_ADDR_MASK 0x000FFFFFFFFFF000ULL

static void memset(void *dest, int value, size_t n);

static uint64_t pool_alloc(struct page_pool *pool) {
    if (pool->used + PAGE_SIZE_4K > pool->size) {
        return 0;
    }
    uint64_t page = pool->base + pool->used;
    pool->used += PAGE_SIZE_4K;
    memset((void *)page, 0, PAGE_SIZE_4K);
    return page;
}

static uint64_t *get_next_table(uint64_t *table, unsigned index,
                                struct page_pool *pool) {
    if (!(table[index] & PTE_PRESENT)) {
        uint64_t page = pool_alloc(pool);
        if (page == 0) {
            return nullptr;
        }
        table[index] = page | PTE_PRESENT | PTE_WRITE;
    }
    return (uint64_t *)(table[index] & PTE_ADDR_MASK);
}

// False if the pool ran out.
static bool map_2mb(uint64_t *pml4, uint64_t vaddr, uint64_t paddr,
                    struct page_pool *pool) {
    unsigned pml4_index = (vaddr >> 39) & 0x1FF;
    unsigned pdpt_index = (vaddr >> 30) & 0x1FF;
    unsigned pd_index = (vaddr >> 21) & 0x1FF;

    uint64_t *pdpt = get_next_table(pml4, pml4_index, pool);
    if (!pdpt) {
        return false;
    }
    uint64_t *pd = get_next_table(pdpt, pdpt_index, pool);
    if (!pd) {
        return false;
    }

    pd[pd_index] =
        (paddr & ~(PAGE_SIZE_2M - 1)) | PTE_PRESENT | PTE_WRITE | PTE_HUGE;
    return true;
}

static bool identity_map_range(uint64_t *pml4, uint64_t start, uint64_t size,
                               struct page_pool *pool) {
    uint64_t addr = start & ~(PAGE_SIZE_2M - 1);
    uint64_t end = (start + size + PAGE_SIZE_2M - 1) & ~(PAGE_SIZE_2M - 1);

    for (; addr < end; addr += PAGE_SIZE_2M) {
        if (!map_2mb(pml4, addr, addr, pool)) {
            return false;
        }
    }
    return true;
}

uint64_t paging_init(struct page_pool *pool, const struct mem_range *ranges,
                     size_t range_count, uint64_t kernel_phys_base,
                     uint64_t kernel_virt_base, uint64_t kernel_size) {
    uint64_t pml4_addr = pool_alloc(pool);
    if (pml4_addr == 0) {
        return 0;
    }
    uint64_t *pml4 = (uint64_t *)pml4_addr;

    for (size_t i = 0; i < range_count; i++) {
        if (ranges[i].size == 0) {
            continue;
        }
        if (!identity_map_range(pml4, ranges[i].base, ranges[i].size, pool)) {
            return 0;
        }
    }

    uint64_t virt_offset = kernel_virt_base - kernel_phys_base;
    uint64_t virt_start = kernel_virt_base & ~(PAGE_SIZE_2M - 1);
    uint64_t virt_end = (kernel_virt_base + kernel_size + PAGE_SIZE_2M - 1) &
                        ~(PAGE_SIZE_2M - 1);
    for (uint64_t virt_addr = virt_start; virt_addr < virt_end;
         virt_addr += PAGE_SIZE_2M) {
        if (!map_2mb(pml4, virt_addr, virt_addr - virt_offset, pool)) {
            return 0;
        }
    }

    return pml4_addr;
}

static void memset(void *dest, int value, size_t n) {
    unsigned char *dest_bytes = dest;
    for (size_t i = 0; i < n; i++) {
        dest_bytes[i] = value;
    }
}
