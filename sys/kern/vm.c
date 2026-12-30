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

#define MMAP_TOP (USER_STACK_TOP - USER_STACK_MAX - MMAP_GAP)

static uintptr_t page_round_up(uintptr_t v) {
    return (v + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

static uint64_t pte_flags(int prot) {
    if (prot == PROT_NONE) {
        return 0;
    }
    return pmap_user_flags(prot & PROT_WRITE, prot & PROT_EXEC);
}

static void area_free(struct vm_area *a) {
    if (a->obj) {
        vobj_unlink(a->obj, a);
        vobj_put(a->obj);
    }
    if (a->vn) {
        vnode_put(a->vn);
    }
    kfree(a);
}

static void area_dup(struct vm_area *a) {
    if (a->vn) {
        vnode_ref(a->vn);
    }
    if (a->obj) {
        vobj_ref(a->obj);
        vobj_link(a->obj, a);
    }
}

static struct vm_area *find_area(struct vmspace *vm, uintptr_t va) {
    for (struct vm_area *a = vm->areas; a && a->start <= va; a = a->next) {
        if (va < a->end) {
            return a;
        }
    }
    return nullptr;
}

static bool is_range_free(struct vmspace *vm, uintptr_t start, uintptr_t end) {
    for (struct vm_area *a = vm->areas; a && a->start < end; a = a->next) {
        if (a->end > start) {
            return false;
        }
    }
    return true;
}

static uintptr_t find_free_range(struct vmspace *vm, size_t len) {
    uintptr_t best = 0, lo = USER_BASE, top = vm->mmap_top;
    struct vm_area *a = vm->areas;
    while (lo < top) {
        uintptr_t hi = a && a->start < top ? a->start : top;
        if (hi - lo >= len) {
            best = hi - len;
        }
        if (!a) {
            break;
        }
        lo = a->end;
        a = a->next;
    }
    return best;
}

static struct vm_area *split(struct vm_area *a, uintptr_t at) {
    struct vm_area *b = kmalloc(sizeof(*b));
    if (!b) {
        return nullptr;
    }
    *b = *a;
    b->start = at;
    b->offset += at - a->start;
    area_dup(b);
    a->end = at;
    a->next = b;
    return b;
}

static void free_pages(struct vmspace *vm, uintptr_t start, uintptr_t end) {
    for (uintptr_t va = start; va < end; va += PAGE_SIZE) {
        uint64_t pte = pmap_remove(vm->pmap, va);
        if ((pte & PMAP_PRESENT) && !(pte & PMAP_SHARED)) {
            pmm_page_unref(pte & PMAP_ADDR);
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
    for (struct vm_area *a = vm->areas; a; a = a->next) {
        if (a->obj) {
            vobj_unlink(a->obj, a);
        }
    }
    pmap_clear_user(vm->pmap);
    while (vm->areas) {
        struct vm_area *a = vm->areas;
        vm->areas = a->next;
        area_free(a);
    }
    vm->brk_base = vm->brk = 0;
}

void vm_destroy(struct vmspace *vm) {
    vm_clear(vm);
    pmap_destroy(vm->pmap);
    kfree(vm);
}

static int copy_locked(struct vmspace *dst, struct vmspace *src) {
    struct vm_area **tail = &dst->areas;
    for (struct vm_area *a = src->areas; a; a = a->next) {
        struct vm_area *b = kmalloc(sizeof(*b));
        if (!b) {
            return -ENOMEM;
        }
        *b = *a;
        b->next = nullptr;
        b->vm = dst;
        area_dup(b);
        *tail = b;
        tail = &b->next;
    }
    dst->brk_base = src->brk_base;
    dst->brk = src->brk;
    dst->stack_top = src->stack_top;
    dst->mmap_top = src->mmap_top;
    return pmap_copy_user(dst->pmap, src->pmap) == 0 ? 0 : -ENOMEM;
}

int vm_copy(struct vmspace *dst, struct vmspace *src) {
    mutex_lock(&src->lock);
    int err = copy_locked(dst, src);
    mutex_unlock(&src->lock);
    return err;
}

static int mergeable(struct vm_area *a, int prot) {
    return a && !a->vn && !a->obj && a->prot == prot;
}

int vm_map(struct vmspace *vm, uintptr_t start, uintptr_t end, int prot,
           struct vnode *vn, uint64_t off, uintptr_t file_end) {
    if (!is_range_free(vm, start, end)) {
        return -EINVAL;
    }
    struct vm_area **pp = &vm->areas, *prev = nullptr;
    while (*pp && (*pp)->start < start) {
        prev = *pp;
        pp = &(*pp)->next;
    }
    struct vm_area *next = *pp;

    if (!vn && mergeable(prev, prot) && prev->end == start) {
        prev->end = end;
        if (mergeable(next, prot) && next->start == end) {
            prev->end = next->end;
            prev->next = next->next;
            kfree(next);
        }
        return 0;
    }
    if (!vn && mergeable(next, prot) && next->start == end) {
        next->start = start;
        return 0;
    }

    struct vm_area *a = kmalloc(sizeof(*a));
    if (!a) {
        return -ENOMEM;
    }
    *a = (struct vm_area){.start = start,
                          .end = end,
                          .prot = prot,
                          .vn = vn ? vnode_ref(vn) : nullptr,
                          .offset = off,
                          .file_end = file_end,
                          .maxprot = PROT_READ | PROT_WRITE | PROT_EXEC,
                          .next = next};
    *pp = a;
    return 0;
}

static int map_object(struct vmspace *vm, uintptr_t start, uintptr_t end,
                      int prot, int maxprot, struct vnode *vn, struct vobj *obj,
                      uint64_t off) {
    if (!is_range_free(vm, start, end)) {
        return -EINVAL;
    }
    struct vm_area *a = kmalloc(sizeof(*a));
    if (!a) {
        return -ENOMEM;
    }
    struct vm_area **pp = &vm->areas;
    while (*pp && (*pp)->start < start) {
        pp = &(*pp)->next;
    }
    *a = (struct vm_area){.start = start,
                          .end = end,
                          .prot = prot,
                          .vn = vn ? vnode_ref(vn) : nullptr,
                          .offset = off,
                          .obj = obj,
                          .vm = vm,
                          .maxprot = maxprot,
                          .next = *pp};
    vobj_link(obj, a);
    *pp = a;
    return 0;
}

static int carve(struct vmspace *vm, uintptr_t start, uintptr_t end,
                 struct vm_area ***first) {
    struct vm_area **pp = &vm->areas;
    while (*pp && (*pp)->end <= start) {
        pp = &(*pp)->next;
    }
    if (*pp && (*pp)->start < start) {
        if (!split(*pp, start)) {
            return -ENOMEM;
        }
        pp = &(*pp)->next;
    }
    *first = pp;
    for (struct vm_area *a = *pp; a && a->start < end; a = a->next) {
        if (a->end > end && !split(a, end)) {
            return -ENOMEM;
        }
    }
    return 0;
}

int vm_unmap(struct vmspace *vm, uintptr_t start, uintptr_t end) {
    struct vm_area **pp;
    int err = carve(vm, start, end, &pp);
    if (err) {
        return err;
    }
    while (*pp && (*pp)->start < end) {
        struct vm_area *a = *pp;
        *pp = a->next;
        free_pages(vm, a->start, a->end);
        area_free(a);
    }
    return 0;
}

static int vm_protect(struct vmspace *vm, uintptr_t start, uintptr_t end,
                      int prot) {
    uintptr_t covered = start;
    for (struct vm_area *a = vm->areas; a && covered < end; a = a->next) {
        if (a->end > covered && a->start <= covered) {
            covered = a->end;
        }
    }
    if (covered < end) {
        return -ENOMEM;
    }

    for (struct vm_area *a = vm->areas; a && a->start < end; a = a->next) {
        if (a->end > start && (prot & ~a->maxprot)) {
            return -EACCES;
        }
    }
    struct vm_area **pp;
    int err = carve(vm, start, end, &pp);
    if (err) {
        return err;
    }
    for (struct vm_area *a = *pp; a && a->start < end; a = a->next) {
        a->prot = prot;
        for (uintptr_t va = a->start; va < a->end; va += PAGE_SIZE) {
            pmap_protect(vm->pmap, va, pte_flags(prot));
        }
    }
    return 0;
}

static int fault_locked(struct vmspace *vm, uintptr_t va, int access) {
    struct vm_area *a = find_area(vm, va);
    if (!a) {
        return -EFAULT;
    }
    if (!(a->prot & access)) {
        return -EACCES;
    }
    uintptr_t page = va & ~(PAGE_SIZE - 1);
    uint64_t flags = pte_flags(a->prot);
    uint64_t pte = pmap_pte(vm->pmap, page);
    if (pte & PMAP_PRESENT) {
        uintptr_t old = pte & PMAP_ADDR;
        // Copy on write
        if (access == PROT_WRITE && ~(pte & PMAP_SHARED) &&
            !(pte & PMAP_WRITE) && pmm_page_refs(old) > 1) {
            uintptr_t pa = pmm_alloc_page_dirty();
            if (!pa) {
                return -ENOMEM;
            }
            memcpy(phys_to_virt(pa), phys_to_virt(old), PAGE_SIZE);
            if (pmap_enter(vm->pmap, page, pa, flags) != 0) {
                pmm_free_page(pa);
                return -ENOMEM;
            }
            pmm_page_unref(old);
            return 0;
        }
        pmap_protect(vm->pmap, page, flags);
        return 0;
    }

    if (a->obj) {
        uint64_t idx = (a->offset + (page - a->start)) / PAGE_SIZE;
        if (a->vn && idx * PAGE_SIZE >= a->vn->size) {
            return -EIO;
        }
        uintptr_t pa;
        int err = vobj_page(a->obj, idx, (a->prot & PROT_WRITE) != 0, &pa);
        if (err) {
            return err;
        }
        return pmap_enter(vm->pmap, page, pa, flags | PMAP_SHARED) ? -ENOMEM
                                                                   : 0;
    }

    uintptr_t pa = pmm_alloc_page();
    if (!pa) {
        return -ENOMEM;
    }
    uint8_t *kva = phys_to_virt(pa);
    if (a->vn && page < a->file_end) {
        size_t n =
            a->file_end - page < PAGE_SIZE ? a->file_end - page : PAGE_SIZE;
        if (vnode_read(a->vn, kva, n, a->offset + (page - a->start)) < 0) {
            pmm_free_page(pa);
            return -EIO;
        }
    }
    if (pmap_enter(vm->pmap, page, pa, flags) != 0) {
        pmm_free_page(pa);
        return -ENOMEM;
    }
    return 0;
}

static int fault_once(struct vmspace *vm, uintptr_t va, int access) {
    mutex_lock(&vm->lock);
    int err = fault_locked(vm, va, access);
    mutex_unlock(&vm->lock);
    return err;
}

int vm_fault(struct vmspace *vm, uintptr_t va, int access) {
    if (!vm) {
        return -EFAULT;
    }
    return fault_once(vm, va, access);
}

int vm_prefault(struct vmspace *vm, uintptr_t va, size_t len, int access) {
    uintptr_t end = va + len;
    if (end < va) {
        return -EFAULT;
    }
    for (uintptr_t p = va & ~(PAGE_SIZE - 1); p < end; p += PAGE_SIZE) {
        int err = vm_fault(vm, p, access);
        if (err) {
            return err;
        }
    }
    return 0;
}

int vm_write(struct vmspace *vm, uintptr_t va, const void *src, size_t len) {
    const uint8_t *s = src;
    while (len) {
        size_t in = va & (PAGE_SIZE - 1);
        size_t chunk = PAGE_SIZE - in < len ? PAGE_SIZE - in : len;
        int err = vm_fault(vm, va, PROT_WRITE);
        if (err) {
            return err;
        }
        uintptr_t pa = pmap_pte(vm->pmap, va) & PMAP_ADDR;
        memcpy((uint8_t *)phys_to_virt(pa) + in, s, chunk);
        va += chunk, s += chunk, len -= chunk;
    }
    return 0;
}

static bool is_user_range(uintptr_t addr, size_t size) {
    return !(addr & (PAGE_SIZE - 1)) && addr >= USER_BASE && size &&
           size <= USER_TOP - addr;
}

static uint64_t mapped(struct vmspace *vm) {
    uint64_t n = 0;
    for (struct vm_area *a = vm->areas; a; a = a->next) {
        n += a->end - a->start;
    }
    return n;
}

static bool can_map_more(struct vmspace *vm, uint64_t size) {
    uint64_t lim = rlimit_cur(RLIMIT_AS);
    return lim == RLIM_INFINITY || mapped(vm) + size <= lim;
}

static long do_mmap(uintptr_t addr, size_t len, long prot, long flags, long fd,
                    long off) {
    struct proc *p = curproc();
    struct vmspace *vm = p->vm;
    long type = flags & (MAP_SHARED | MAP_PRIVATE);
    size_t size = page_round_up(len);
    if (!len || (prot & ~7L) || (type != MAP_SHARED && type != MAP_PRIVATE) ||
        (off & (PAGE_SIZE - 1))) {
        return -EINVAL;
    }
    if (size < len || size > USER_TOP) {
        return -ENOMEM;
    }
    struct vnode *vn = nullptr;
    int maxprot = PROT_READ | PROT_WRITE | PROT_EXEC;
    if (!(flags & MAP_ANONYMOUS)) {
        struct file *f = fd_get_io(fd);
        if (!f) {
            return -EBADF;
        }
        if (!f->vnode || !S_ISREG(f->vnode->mode)) {
            return -ENODEV;
        }
        if ((f->flags & O_ACCMODE) == O_WRONLY) {
            return -EACCES;
        }
        vn = f->vnode;
        if (type == MAP_SHARED && (f->flags & O_ACCMODE) != O_RDWR) {
            maxprot &= ~PROT_WRITE;
            if (prot & PROT_WRITE) {
                return -EACCES;
            }
        }
    }

    if (!can_map_more(vm, size)) {
        return -ENOMEM;
    }
    if (flags & MAP_FIXED) {
        if (!is_user_range(addr, size)) {
            return -EINVAL;
        }
        int err = vm_unmap(vm, addr, addr + size);
        if (err) {
            return err;
        }
    } else if (!is_user_range(addr, size) ||
               !is_range_free(vm, addr, addr + size)) {
        if (!(addr = find_free_range(vm, size))) {
            return -ENOMEM;
        }
    }
    if (type == MAP_SHARED) {
        struct vobj *obj = vn ? vfs_vobj(vn) : vobj_create(nullptr);
        if (!obj) {
            return -ENOMEM;
        }
        int err = map_object(vm, addr, addr + size, (int)prot, maxprot, vn, obj,
                             (uint64_t)off);
        if (err) {
            vobj_put(obj);
        }
        return err ? err : (long)addr;
    }
    int err = vm_map(vm, addr, addr + size, (int)prot, vn, (uint64_t)off,
                     addr + size);
    return err ? err : (long)addr;
}

static long do_msync(uintptr_t addr, size_t len, long flags) {
    if ((addr & (PAGE_SIZE - 1)) || (flags & ~7L) ||
        ((flags & MS_ASYNC) && (flags & MS_SYNC))) {
        return -EINVAL;
    }
    struct vmspace *vm = curproc()->vm;
    uintptr_t end = addr + page_round_up(len);
    uintptr_t covered = addr;
    for (struct vm_area *a = vm->areas; a && covered < end; a = a->next) {
        if (a->end > covered && a->start <= covered) {
            covered = a->end;
        }
    }
    if (covered < end) {
        return -ENOMEM;
    }
    int err = 0;
    for (struct vm_area *a = vm->areas; a && a->start < end; a = a->next) {
        if (a->end > addr && a->obj && a->obj->backing) {
            int e = vobj_sync(a->obj);
            err = err ? err : e;
        }
    }
    return err;
}

void vm_futex_key(struct vmspace *vm, uintptr_t addr, int private, void **space,
                  uint64_t *off) {
    *space = vm;
    *off = addr;
    if (private) {
        return;
    }
    mutex_lock(&vm->lock);
    struct vm_area *a = find_area(vm, addr);
    if (a && a->obj) {
        *space = a->obj;
        *off = a->offset + (addr - a->start);
    }
    mutex_unlock(&vm->lock);
}

static long do_brk(uintptr_t addr) {
    struct vmspace *vm = curproc()->vm;
    if (addr < vm->brk_base || addr > vm->mmap_top) {
        return (long)vm->brk;
    }
    uintptr_t old = page_round_up(vm->brk);
    uintptr_t new = page_round_up(addr);
    uint64_t data = rlimit_cur(RLIMIT_DATA);
    if (new > old) {
        if ((data != RLIM_INFINITY && addr - vm->brk_base > data) ||
            !can_map_more(vm, new - old) || !is_range_free(vm, old, new) ||
            vm_map(vm, old, new, PROT_READ | PROT_WRITE, nullptr, 0, 0)) {
            return (long)vm->brk;
        }
    } else if (new < old && vm_unmap(vm, new, old) != 0) {
        return (long)vm->brk;
    }
    vm->brk = addr;
    return (long)vm->brk;
}

long vm_attach(struct vobj *object, uintptr_t addr, size_t len, int prot,
               bool replaces) {
    struct vmspace *vm = curproc()->vm;
    size_t size = page_round_up(len);
    mutex_lock(&vm->lock);

    int err = 0;
    if (!can_map_more(vm, size)) {
        err = -ENOMEM;
    } else if (!addr) {
        // Find room
        addr = find_free_range(vm, size);
        err = addr ? 0 : -ENOMEM;
    } else if (!is_user_range(addr, size)) {
        // Check addr
        err = -EINVAL;
    } else if (replaces) {
        // Make room
        err = vm_unmap(vm, addr, addr + size);
    } else if (!is_range_free(vm, addr, addr + size)) {
        err = -EINVAL;
    }

    // Map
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
              long off) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long r = do_mmap(addr, len, prot, flags, fd, off);
    mutex_unlock(&vm->lock);
    return r;
}

long sys_munmap(uintptr_t addr, size_t len) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long r = vm_unmap(vm, addr, addr + len);
    mutex_unlock(&vm->lock);
    return r;
}

long sys_mprotect(uintptr_t addr, size_t len, long prot) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long r = vm_protect(vm, addr, addr + len, (int)prot);
    mutex_unlock(&vm->lock);
    return r;
}

long sys_brk(uintptr_t addr) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long r = do_brk(addr);
    mutex_unlock(&vm->lock);
    return r;
}

long sys_msync(uintptr_t addr, size_t len, long flags) {
    struct vmspace *vm = curproc()->vm;
    mutex_lock(&vm->lock);
    long r = do_msync(addr, len, flags);
    mutex_unlock(&vm->lock);
    return r;
}
