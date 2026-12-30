#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <kmalloc.h>
#include <memcpy.h>
#include <memset.h>
#include <mutex.h>
#include <proc.h>
#include <resource.h>
#include <vfs.h>
#include <vm.h>
#include <vobj.h>

#include "../mm/pmm.h"
#include "pmap.h"

#define MMAP_TOP (USER_STACK_TOP - USER_STACK_MAX - MMAP_GAP) // without ASLR
#define PROT_ALL (PROT_READ | PROT_WRITE | PROT_EXEC)
#define PROT_RW  (PROT_READ | PROT_WRITE)

static uint64_t prot_to_pte_flags(int prot) {
    if (prot == PROT_NONE) {
        return 0;
    }
    return pmap_get_user_flags(prot & PROT_WRITE, prot & PROT_EXEC);
}

static void free_area(struct vm_area *area) {
    if (area->obj) {
        vobj_remove_area(area->obj, area); // a no-op if vm_clear did it
        vobj_put(area->obj);
    }
    if (area->vnode) {
        vnode_put(area->vnode);
    }
    kfree(area);
}

// area is a copy of another: hold what both now use.
static void take_area_refs(struct vm_area *area) {
    if (area->vnode) {
        vnode_ref(area->vnode);
    }
    if (area->obj) {
        vobj_ref(area->obj);
        vobj_add_area(area->obj, area);
    }
}

static struct vm_area *find_area(struct vmspace *vm, uintptr_t vaddr) {
    for (struct vm_area *area = vm->areas; area && area->start <= vaddr;
         area = area->next) {
        if (vaddr < area->end) {
            return area;
        }
    }
    return nullptr;
}

static bool is_range_free(struct vmspace *vm, uintptr_t start, uintptr_t end) {
    for (struct vm_area *area = vm->areas; area && area->start < end;
         area = area->next) {
        if (area->end > start) {
            return false;
        }
    }
    return true;
}

static bool is_fully_mapped(struct vmspace *vm, uintptr_t start,
                            uintptr_t end) {
    uintptr_t covered = start; // no hole up to here
    for (struct vm_area *area = vm->areas; area && covered < end;
         area = area->next) {
        if (area->start <= covered && area->end > covered) {
            covered = area->end;
        }
    }
    return covered >= end;
}

// The highest gap that is big enough, or 0.
static uintptr_t find_free_range(struct vmspace *vm, size_t len) {
    uintptr_t best = 0;
    uintptr_t gap_start = USER_BASE;
    for (struct vm_area *area = vm->areas; gap_start < vm->mmap_top;
         area = area->next) {
        bool is_last = !area || area->start >= vm->mmap_top;
        uintptr_t gap_end = is_last ? vm->mmap_top : area->start;
        if (gap_end - gap_start >= len) {
            best = gap_end - len;
        }
        if (is_last) {
            break;
        }
        gap_start = area->end;
    }
    return best;
}

// area ends at addr now; the new one, after it, has the rest. Null if there is
// no memory.
static struct vm_area *split_area(struct vm_area *area, uintptr_t addr) {
    struct vm_area *upper = kmalloc(sizeof(*upper));
    if (!upper) {
        return nullptr;
    }
    *upper = *area;
    upper->start = addr;
    upper->offset += addr - area->start;
    take_area_refs(upper);
    area->end = addr;
    area->next = upper;
    return upper;
}

static void free_pages(struct vmspace *vm, uintptr_t start, uintptr_t end) {
    for (uintptr_t vaddr = start; vaddr < end; vaddr += PAGE_SIZE) {
        uint64_t pte = pmap_remove(vm->pmap, vaddr);
        if ((pte & PMAP_PRESENT) && !(pte & PMAP_SHARED)) {
            pmm_unref_page(pte & PMAP_ADDR);
        }
    }
}

struct vmspace *vm_create() {
    struct vmspace *vm = kmalloc(sizeof(*vm));
    if (!vm) {
        return nullptr;
    }
    *vm = (struct vmspace){.stack_top = USER_STACK_TOP, .mmap_top = MMAP_TOP};
    mutex_init(&vm->lock);
    vm->pmap = pmap_create();
    if (!vm->pmap) {
        kfree(vm);
        return nullptr;
    }
    return vm;
}

void vm_clear(struct vmspace *vm) {
    // Out of the objects' lists first: their truncation walks these tables,
    // which go next.
    for (struct vm_area *area = vm->areas; area; area = area->next) {
        if (area->obj) {
            vobj_remove_area(area->obj, area);
        }
    }

    // Empty the tables; free the areas
    pmap_clear_user(vm->pmap);
    while (vm->areas) {
        struct vm_area *area = vm->areas;
        vm->areas = area->next;
        free_area(area);
    }
    vm->brk_base = vm->brk = 0;
}

void vm_destroy(struct vmspace *vm) {
    vm_clear(vm);
    pmap_destroy(vm->pmap);
    kfree(vm);
}

static int copy_areas(struct vmspace *dest, struct vmspace *src) {
    struct vm_area **tail = &dest->areas;
    for (struct vm_area *area = src->areas; area; area = area->next) {
        struct vm_area *copy = kmalloc(sizeof(*copy));
        if (!copy) {
            return -ENOMEM;
        }
        *copy = *area;
        copy->next = nullptr;
        copy->vm = dest;
        take_area_refs(copy);
        *tail = copy;
        tail = &copy->next;
    }
    dest->brk_base = src->brk_base;
    dest->brk = src->brk;
    dest->stack_top = src->stack_top;
    dest->mmap_top = src->mmap_top;
    return pmap_copy_user(dest->pmap, src->pmap) == 0 ? 0 : -ENOMEM;
}

int vm_copy(struct vmspace *dest, struct vmspace *src) {
    mutex_lock(&src->lock);
    int err = copy_areas(dest, src);
    mutex_unlock(&src->lock);
    return err;
}

static bool is_mergeable(struct vm_area *area, int prot) {
    return area && !area->vnode && !area->obj && area->prot == prot;
}

int vm_map(struct vmspace *vm, uintptr_t start, uintptr_t end, int prot,
           struct vnode *vnode, uint64_t offset, uintptr_t file_end) {
    if (!is_range_free(vm, start, end)) {
        return -EINVAL;
    }
    struct vm_area **link = &vm->areas, *prev = nullptr;
    while (*link && (*link)->start < start) {
        prev = *link;
        link = &prev->next;
    }
    struct vm_area *next = *link;

    // Anonymous neighbours grow instead, so brk stays one area.
    if (!vnode && is_mergeable(prev, prot) && prev->end == start) {
        prev->end = end;
        if (is_mergeable(next, prot) && next->start == end) {
            prev->end = next->end;
            prev->next = next->next;
            kfree(next);
        }
        return 0;
    }
    if (!vnode && is_mergeable(next, prot) && next->start == end) {
        next->start = start;
        return 0;
    }

    struct vm_area *area = kmalloc(sizeof(*area));
    if (!area) {
        return -ENOMEM;
    }
    *area = (struct vm_area){.start = start,
                             .end = end,
                             .prot = prot,
                             .vnode = vnode ? vnode_ref(vnode) : nullptr,
                             .offset = offset,
                             .file_end = file_end,
                             .max_prot = PROT_ALL,
                             .next = next};
    *link = area;
    return 0;
}

// MAP_SHARED: obj's reference goes to the area.
static int map_object(struct vmspace *vm, uintptr_t start, uintptr_t end,
                      int prot, int max_prot, struct vnode *vnode,
                      struct vobj *obj, uint64_t offset) {
    if (!is_range_free(vm, start, end)) {
        return -EINVAL;
    }

    // Find its place, in order of address
    struct vm_area *area = kmalloc(sizeof(*area));
    if (!area) {
        return -ENOMEM;
    }
    struct vm_area **link = &vm->areas;
    while (*link && (*link)->start < start) {
        link = &(*link)->next;
    }

    // Fill it in; add it to the space and to the object
    *area = (struct vm_area){.start = start,
                             .end = end,
                             .prot = prot,
                             .vnode = vnode ? vnode_ref(vnode) : nullptr,
                             .offset = offset,
                             .obj = obj,
                             .vm = vm,
                             .max_prot = max_prot,
                             .next = *link};
    vobj_add_area(obj, area);
    *link = area;
    return 0;
}

// Splits the areas at start and end; *first is the first one inside.
static int split_at_ends(struct vmspace *vm, uintptr_t start, uintptr_t end,
                         struct vm_area ***first) {
    struct vm_area **link = &vm->areas;
    while (*link && (*link)->end <= start) {
        link = &(*link)->next;
    }
    if (*link && (*link)->start < start) {
        if (!split_area(*link, start)) {
            return -ENOMEM;
        }
        link = &(*link)->next;
    }
    *first = link;
    for (struct vm_area *area = *link; area && area->start < end;
         area = area->next) {
        if (area->end > end && !split_area(area, end)) {
            return -ENOMEM;
        }
    }
    return 0;
}

int vm_unmap(struct vmspace *vm, uintptr_t start, uintptr_t end) {
    struct vm_area **link;
    int err = split_at_ends(vm, start, end, &link);
    if (err) {
        return err;
    }
    while (*link && (*link)->start < end) {
        struct vm_area *area = *link;
        *link = area->next;
        free_pages(vm, area->start, area->end);
        free_area(area);
    }
    return 0;
}

static int protect_range(struct vmspace *vm, uintptr_t start, uintptr_t end,
                         int prot) {
    if (!is_fully_mapped(vm, start, end)) {
        return -ENOMEM; // as POSIX says
    }

    for (struct vm_area *area = vm->areas; area && area->start < end;
         area = area->next) {
        if (area->end > start && (prot & ~area->max_prot)) {
            return -EACCES; // more than its file was opened for
        }
    }
    struct vm_area **link;
    int err = split_at_ends(vm, start, end, &link);
    if (err) {
        return err;
    }
    for (struct vm_area *area = *link; area && area->start < end;
         area = area->next) {
        area->prot = prot;
        for (uintptr_t vaddr = area->start; vaddr < area->end;
             vaddr += PAGE_SIZE) {
            pmap_protect(vm->pmap, vaddr, prot_to_pte_flags(prot));
        }
    }
    return 0;
}

// Puts a page just allocated at vaddr; frees it if that cannot be done.
static int map_new_page(struct vmspace *vm, uintptr_t vaddr, uintptr_t paddr,
                        uint64_t flags) {
    if (pmap_enter(vm->pmap, vaddr, paddr, flags) != 0) {
        pmm_free_page(paddr);
        return -ENOMEM;
    }
    return 0;
}

// A copy of the page at src put at vaddr, for this address space only.
static int map_copy(struct vmspace *vm, uintptr_t vaddr, uintptr_t src,
                    uint64_t flags) {
    uintptr_t paddr = pmm_alloc_page_dirty();
    if (!paddr) {
        return -ENOMEM;
    }
    memcpy(phys_to_virt(paddr), phys_to_virt(src), PAGE_SIZE);
    return map_new_page(vm, vaddr, paddr, flags);
}

// Read-only in the tables, and someone else has it too: shared since a fork.
// The pages of a shared mapping are never copied.
static bool needs_copy(uint64_t pte) {
    return !(pte & (PMAP_WRITE | PMAP_SHARED)) &&
           pmm_get_page_refs(pte & PMAP_ADDR) > 1;
}

// The page is there, but the access was refused: copied for a write, or
// allowed.
static int fault_present(struct vmspace *vm, struct vm_area *area,
                         uintptr_t page, uint64_t pte, int access) {
    uint64_t flags = prot_to_pte_flags(area->prot);
    if (access == PROT_WRITE && needs_copy(pte)) {
        int err = map_copy(vm, page, pte & PMAP_ADDR, flags);
        if (!err) {
            pmm_unref_page(pte & PMAP_ADDR);
        }
        return err;
    }
    // stale, or the last holder: writable as it is
    pmap_protect(vm->pmap, page, flags);
    return 0;
}

static uint64_t get_page_index(const struct vm_area *area, uintptr_t page) {
    return (area->offset + (page - area->start)) / PAGE_SIZE;
}

// A shared mapping: the object's own page goes in.
static int fault_shared(struct vmspace *vm, struct vm_area *area,
                        uintptr_t page, int access) {
    (void)access;
    uint64_t index = get_page_index(area, page);
    if (area->vnode && index * PAGE_SIZE >= area->vnode->size) {
        return -EIO; // past the file's end: SIGBUS
    }

    // Get the page, held
    uint64_t flags = prot_to_pte_flags(area->prot);
    uintptr_t paddr;
    // Writable means dirty: no fault tells us of the first write.
    int how = VOBJ_HOLD | ((area->prot & PROT_WRITE) ? VOBJ_DIRTY : 0);
    int err = vobj_get_page(area->obj, index, how, &paddr);
    if (err) {
        return err;
    }

    // Map it; take it out again if the file was cut meanwhile: the next fault
    // sees that
    err = pmap_enter(vm->pmap, page, paddr, flags | PMAP_SHARED) ? -ENOMEM : 0;
    if (!err && vobj_find_page(area->obj, index) != paddr) {
        pmap_remove(vm->pmap, page);
    }
    pmm_unref_page(paddr);
    return err;
}

// A page of its own: zeroed, with the file's bytes read in if the area has a
// file.
static int fault_private(struct vmspace *vm, struct vm_area *area,
                         uintptr_t page) {
    uintptr_t paddr = pmm_alloc_page(); // zeroed
    if (!paddr) {
        return -ENOMEM;
    }
    if (area->vnode && page < area->file_end) {
        size_t left = area->file_end - page;
        size_t len = left < PAGE_SIZE ? left : PAGE_SIZE;
        if (vnode_read(area->vnode, phys_to_virt(paddr), len,
                       area->offset + (page - area->start)) < 0) {
            pmm_free_page(paddr);
            return -EIO;
        }
    }
    return map_new_page(vm, page, paddr, prot_to_pte_flags(area->prot));
}

static int fault_locked(struct vmspace *vm, uintptr_t vaddr, int access) {
    // Find the area; check its permission
    struct vm_area *area = find_area(vm, vaddr);
    if (!area) {
        return -EFAULT;
    }
    if (!(area->prot & access)) {
        return -EACCES; // mapped, but not for this
    }

    // Do what the page needs
    uintptr_t page = page_round_down(vaddr);
    uint64_t pte = pmap_get_entry(vm->pmap, page);
    if (pte & PMAP_PRESENT) {
        return fault_present(vm, area, page, pte, access);
    }
    if (area->obj) {
        return fault_shared(vm, area, page, access);
    }
    return fault_private(vm, area, page);
}

static int fault_once(struct vmspace *vm, uintptr_t vaddr, int access) {
    mutex_lock(&vm->lock);
    int err = fault_locked(vm, vaddr, access);
    mutex_unlock(&vm->lock);
    return err;
}

int vm_fault(struct vmspace *vm, uintptr_t vaddr, int access) {
    if (!vm) {
        return -EFAULT;
    }
    return fault_once(vm, vaddr, access);
}

// Every page of the range in, for copies made where faults cannot be.
int vm_prefault(struct vmspace *vm, uintptr_t vaddr, size_t len, int access) {
    uintptr_t end = vaddr + len;
    if (end < vaddr) {
        return -EFAULT;
    }
    for (uintptr_t page = page_round_down(vaddr); page < end;
         page += PAGE_SIZE) {
        int err = vm_fault(vm, page, access);
        if (err) {
            return err;
        }
    }
    return 0;
}

int vm_write(struct vmspace *vm, uintptr_t vaddr, const void *src, size_t len) {
    const uint8_t *src_bytes = src;
    while (len) {
        size_t page_offset = vaddr & (PAGE_SIZE - 1);
        size_t chunk =
            PAGE_SIZE - page_offset < len ? PAGE_SIZE - page_offset : len;
        int err = vm_fault(vm, vaddr, PROT_WRITE);
        if (err) {
            return err;
        }
        uintptr_t paddr = pmap_get_entry(vm->pmap, vaddr) & PMAP_ADDR;
        memcpy((uint8_t *)phys_to_virt(paddr) + page_offset, src_bytes, chunk);
        vaddr += chunk;
        src_bytes += chunk;
        len -= chunk;
    }
    return 0;
}

static bool is_user_range(uintptr_t addr, size_t size) {
    return !(addr & (PAGE_SIZE - 1)) && addr >= USER_BASE && size &&
           size <= USER_TOP - addr;
}

static uint64_t count_mapped_bytes(struct vmspace *vm) {
    uint64_t size = 0;
    for (struct vm_area *area = vm->areas; area; area = area->next) {
        size += area->end - area->start;
    }
    return size;
}

// RLIMIT_AS, for growing by size bytes.
static bool can_map_more(struct vmspace *vm, uint64_t size) {
    uint64_t limit = rlimit_get(RLIMIT_AS);
    return limit == RLIM_INFINITY || count_mapped_bytes(vm) + size <= limit;
}

// The file that mmap's fd names, if it may be mapped so.
// *max_prot is what mprotect may allow later.
static long find_mmap_file(long fd, long type, long prot, struct vnode **vnode,
                           int *max_prot) {
    struct file *file = fd_get_io(fd);
    if (!file) {
        return -EBADF;
    }
    if (!file->vnode || !S_ISREG(file->vnode->mode)) {
        return -ENODEV;
    }
    int mode = file->flags & O_ACCMODE;
    if (mode == O_WRONLY) {
        return -EACCES;
    }
    if (type == MAP_SHARED && mode != O_RDWR) { // writes would reach the file
        if (prot & PROT_WRITE) {
            return -EACCES;
        }
        *max_prot = PROT_ALL & ~PROT_WRITE;
    }
    *vnode = file->vnode;
    return 0;
}

// Where mmap puts size bytes: at addr if it can, or it must; 0 or an error.
static int choose_mmap_addr(struct vmspace *vm, uintptr_t *addr, size_t size,
                            bool fixed) {
    if (fixed) {
        return is_user_range(*addr, size) ? vm_unmap(vm, *addr, *addr + size)
                                          : -EINVAL;
    }
    if (!is_user_range(*addr, size) ||
        !is_range_free(vm, *addr, *addr + size)) {
        *addr = find_free_range(vm, size);
    }
    return *addr ? 0 : -ENOMEM;
}

static long do_mmap(uintptr_t addr, size_t len, long prot, long flags, long fd,
                    long offset) {
    // Check the arguments
    struct vmspace *vm = curproc()->vm;
    long type = flags & (MAP_SHARED | MAP_PRIVATE);
    size_t size = page_round_up(len);
    if (!len || (prot & ~(long)PROT_ALL) ||
        (type != MAP_SHARED && type != MAP_PRIVATE) ||
        (offset & (PAGE_SIZE - 1))) {
        return -EINVAL;
    }
    if (size < len || size > USER_TOP) {
        return -ENOMEM;
    }

    // Find the file
    struct vnode *vnode = nullptr;
    int max_prot = PROT_ALL;
    if (!(flags & MAP_ANONYMOUS)) {
        long err = find_mmap_file(fd, type, prot, &vnode, &max_prot);
        if (err) {
            return err;
        }
    }

    // Choose the place
    if (!can_map_more(vm, size)) {
        return -ENOMEM;
    }
    int err = choose_mmap_addr(vm, &addr, size, flags & MAP_FIXED);
    if (err) {
        return err;
    }

    // Map it, shared or private
    if (type == MAP_SHARED) {
        struct vobj *obj = vnode ? vfs_get_vobj(vnode) : vobj_create(nullptr);
        if (!obj) {
            return -ENOMEM;
        }
        err = map_object(vm, addr, addr + size, prot, max_prot, vnode, obj,
                         offset);
        if (err) {
            vobj_put(obj);
        }
        return err ? err : (long)addr;
    }
    err = vm_map(vm, addr, addr + size, prot, vnode, offset, addr + size);
    return err ? err : (long)addr;
}

static long do_msync(uintptr_t addr, size_t len, long flags) {
    // Check the arguments
    if ((addr & (PAGE_SIZE - 1)) ||
        (flags & ~(long)(MS_ASYNC | MS_INVALIDATE | MS_SYNC)) ||
        ((flags & MS_ASYNC) && (flags & MS_SYNC))) {
        return -EINVAL;
    }

    // Check all of it is mapped
    struct vmspace *vm = curproc()->vm;
    uintptr_t end = addr + page_round_up(len);
    if (end < addr || !is_fully_mapped(vm, addr, end)) {
        return -ENOMEM; // part of it is not mapped
    }

    // Write back each file's object
    int err = 0;
    for (struct vm_area *area = vm->areas; area && area->start < end;
         area = area->next) {
        if (area->end > addr && area->obj && area->obj->backing) {
            int sync_err = vobj_sync(area->obj);
            err = err ? err : sync_err;
        }
    }
    return err;
}

void vm_get_futex_key(struct vmspace *vm, uintptr_t addr, bool private,
                      void **space, uint64_t *offset) {
    *space = vm;
    *offset = addr;
    if (private) {
        return;
    }
    mutex_lock(&vm->lock);
    struct vm_area *area = find_area(vm, addr);
    if (area && area->obj) {
        *space = area->obj;
        *offset = area->offset + (addr - area->start);
    }
    mutex_unlock(&vm->lock);
}

static long do_munmap(uintptr_t addr, size_t len) {
    if (!is_user_range(addr, page_round_up(len)) || page_round_up(len) < len) {
        return -EINVAL;
    }
    return vm_unmap(curproc()->vm, addr, addr + page_round_up(len));
}

static long do_mprotect(uintptr_t addr, size_t len, long prot) {
    if ((addr & (PAGE_SIZE - 1)) || (prot & ~(long)PROT_ALL)) {
        return -EINVAL;
    }
    if (!len) {
        return 0;
    }
    if (!is_user_range(addr, page_round_up(len)) || page_round_up(len) < len) {
        return -ENOMEM;
    }
    return protect_range(curproc()->vm, addr, addr + page_round_up(len), prot);
}

// heap_size is what it comes to, for RLIMIT_DATA.
static bool grow_heap(struct vmspace *vm, uintptr_t start, uintptr_t end,
                      uint64_t heap_size) {
    uint64_t limit = rlimit_get(RLIMIT_DATA);
    if ((limit != RLIM_INFINITY && heap_size > limit) ||
        !can_map_more(vm, end - start)) {
        return false;
    }
    return is_range_free(vm, start, end) &&
           vm_map(vm, start, end, PROT_RW, nullptr, 0, 0) == 0;
}

static long do_brk(uintptr_t addr) {
    // Out of range: return the old break
    struct vmspace *vm = curproc()->vm;
    if (addr < vm->brk_base || addr > vm->mmap_top) {
        return vm->brk;
    }

    // Grow or shrink, by pages
    uintptr_t old_end = page_round_up(vm->brk);
    uintptr_t new_end = page_round_up(addr);
    if (new_end > old_end &&
        !grow_heap(vm, old_end, new_end, addr - vm->brk_base)) {
        return vm->brk;
    }
    if (new_end < old_end && vm_unmap(vm, new_end, old_end) != 0) {
        return vm->brk;
    }

    // Set the new break
    vm->brk = addr;
    return addr;
}

// shmat's: map an object shared, at addr or, if that is 0, where there is room.
// Returns the address, or an error.
long vm_attach(struct vobj *object, uintptr_t addr, size_t len, int prot,
               bool replaces) {
    struct vmspace *vm = curproc()->vm;
    size_t size = page_round_up(len);
    mutex_lock(&vm->lock);

    // Find room, or check that there is some at addr, or make it
    int err = 0;
    if (!can_map_more(vm, size)) {
        err = -ENOMEM;
    } else if (!addr) {
        addr = find_free_range(vm, size);
        err = addr ? 0 : -ENOMEM;
    } else if (!is_user_range(addr, size)) {
        err = -EINVAL;
    } else if (replaces) {
        err = vm_unmap(vm, addr, addr + size);
    } else if (!is_range_free(vm, addr, addr + size)) {
        err = -EINVAL;
    }

    // Map it there, with a reference of the area's own
    if (!err) {
        err = map_object(vm, addr, addr + size, prot, prot, nullptr,
                         vobj_ref(object), 0);
        if (err) {
            vobj_put(object);
        }
    }
    mutex_unlock(&vm->lock);
    return err ? err : (long)addr;
}

// The end of the attachment that starts with area. mprotect may have split it:
// then the next area goes on with the offsets where this one stopped. Another
// attachment's offsets start at 0.
static uintptr_t find_attachment_end(const struct vm_area *area) {
    uintptr_t start = area->start;
    const struct vm_area *next = area->next;
    while (next && next->start == area->end && next->obj == area->obj &&
           next->offset == next->start - start) {
        area = next;
        next = area->next;
    }
    return area->end;
}

// shmdt's: unmap the attachment that starts at addr, if is_ours accepts its
// object. *detached gets that object, only to be compared: there is no
// reference to it any more.
int vm_detach(uintptr_t addr, bool (*is_ours)(struct vobj *object),
              struct vobj **detached) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    struct vm_area *area = find_area(vm, addr);
    bool is_attachment =
        area && area->start == addr && area->obj && area->offset == 0;
    int err = -EINVAL;
    if (is_attachment && is_ours(area->obj)) {
        *detached = area->obj;
        err = vm_unmap(vm, addr, find_attachment_end(area));
    }
    mutex_unlock(&vm->lock);
    return err;
}

long sys_mmap(uintptr_t addr, size_t len, long prot, long flags, long fd,
              long offset) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long result = do_mmap(addr, len, prot, flags, fd, offset);
    mutex_unlock(&vm->lock);
    return result;
}

long sys_munmap(uintptr_t addr, size_t len) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long result = do_munmap(addr, len);
    mutex_unlock(&vm->lock);
    return result;
}

long sys_mprotect(uintptr_t addr, size_t len, long prot) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long result = do_mprotect(addr, len, prot);
    mutex_unlock(&vm->lock);
    return result;
}

long sys_brk(uintptr_t addr) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long result = do_brk(addr);
    mutex_unlock(&vm->lock);
    return result;
}

long sys_msync(uintptr_t addr, size_t len, long flags) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long result = do_msync(addr, len, flags);
    mutex_unlock(&vm->lock);
    return result;
}
