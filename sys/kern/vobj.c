#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <kmalloc.h>
#include <memcpy.h>
#include <memset.h>
#include <mutex.h>
#include <spinlock.h>
#include <vfs.h>
#include <vm.h>
#include <vobj.h>

#include "../mm/pmm.h"
#include "pmap.h"

#define INDEX_BITS    9
#define TABLE_ENTRIES (1 << INDEX_BITS)
// 512 GiB of them
#define MAX_PAGES ((uint64_t)TABLE_ENTRIES * TABLE_ENTRIES * TABLE_ENTRIES)

static struct spinlock obj_lock = {.name = "vobj"}; // refs and areas
static uint64_t dirty_page_count; // pages to write back, everywhere

// Only a file's pages are ever written back, so only those are marked.
static void set_dirty(struct vobj *obj, uintptr_t *slot) {
    if (obj->backing && !(*slot & VOBJ_DIRTY)) {
        *slot |= VOBJ_DIRTY;
        __atomic_add_fetch(&dirty_page_count, 1, __ATOMIC_RELAXED);
    }
}

static void clear_dirty(uintptr_t *slot) {
    if (*slot & VOBJ_DIRTY) {
        *slot &= ~(uintptr_t)VOBJ_DIRTY;
        __atomic_sub_fetch(&dirty_page_count, 1, __ATOMIC_RELAXED);
    }
}

struct vobj *vobj_create(struct vnode *backing) {
    struct vobj *obj = kmalloc(sizeof(*obj));
    if (!obj) {
        return nullptr;
    }
    *obj = (struct vobj){.refs = 1, .backing = backing};
    mutex_init(&obj->lock);
    return obj;
}

struct vobj *vobj_ref(struct vobj *obj) {
    uint64_t flags = spin_lock_irqsave(&obj_lock);
    obj->refs++;
    spin_unlock_irqrestore(&obj_lock, flags);
    return obj;
}

void vobj_add_area(struct vobj *obj, struct vm_area *area) {
    uint64_t flags = spin_lock_irqsave(&obj_lock);
    area->obj_next = obj->areas;
    obj->areas = area;
    spin_unlock_irqrestore(&obj_lock, flags);
}

void vobj_remove_area(struct vobj *obj, struct vm_area *area) {
    uint64_t flags = spin_lock_irqsave(&obj_lock);
    for (struct vm_area **link = &obj->areas; *link;
         link = &(*link)->obj_next) {
        if (*link == area) {
            *link = area->obj_next;
            break;
        }
    }
    spin_unlock_irqrestore(&obj_lock, flags);
}

// Every mapping of the pages from first on goes, in whatever process.
static void unmap_pages_from(struct vobj *obj, uint64_t first) {
    uint64_t flags = spin_lock_irqsave(&obj_lock);
    for (struct vm_area *area = obj->areas; area; area = area->obj_next) {
        uint64_t index = area->offset / PAGE_SIZE;
        for (uintptr_t vaddr = area->start; vaddr < area->end;
             vaddr += PAGE_SIZE, index++) {
            if (index >= first) {
                pmap_remove(area->vm->pmap, vaddr);
            }
        }
    }
    spin_unlock_irqrestore(&obj_lock, flags);
}

static void *make_table() {
    void *table = kmalloc(TABLE_ENTRIES * sizeof(void *));
    if (table) {
        memset(table, 0, TABLE_ENTRIES * sizeof(void *));
    }
    return table;
}

// The table at *link, made if missing and create says so; null if there is
// none.
static void *get_table(void **link, bool create) {
    if (*link) {
        return *link; // as nearly always
    }
    if (create) {
        *link = make_table();
    }
    return *link;
}

// The slot for the page at index, in the last of three levels of tables; those
// on the way are made if create says so.
static uintptr_t *get_slot(struct vobj *obj, uint64_t index, bool create) {
    if (index >= MAX_PAGES) {
        return nullptr;
    }

    // Go down two levels of tables
    void **link = (void **)&obj->root;
    for (int level = 2; level > 0; level--) {
        void **table = get_table(link, create);
        if (!table) {
            return nullptr;
        }
        link = &table[(index >> (INDEX_BITS * level)) % TABLE_ENTRIES];
    }

    // At the last level: find the slot
    uintptr_t *slots = get_table(link, create);
    return slots ? &slots[index % TABLE_ENTRIES] : nullptr;
}

// Every page from first on, to visit; the tables stay.
static void for_each_page(struct vobj *obj, uint64_t first,
                          void (*visit)(struct vobj *, uint64_t index,
                                        uintptr_t *slot, void *arg),
                          void *arg) {
    uintptr_t **top = obj->root;
    for (uint64_t i = 0; top && i < TABLE_ENTRIES; i++) {
        uintptr_t **middle = (uintptr_t **)top[i];
        for (uint64_t j = 0; middle && j < TABLE_ENTRIES; j++) {
            uintptr_t *slots = middle[j];
            for (uint64_t k = 0; slots && k < TABLE_ENTRIES; k++) {
                uint64_t index =
                    (i << (2 * INDEX_BITS)) | (j << INDEX_BITS) | k;
                if (slots[k] && index >= first) {
                    visit(obj, index, &slots[k], arg);
                }
            }
        }
    }
}

static void free_tables(uintptr_t **top) {
    for (int i = 0; top && i < TABLE_ENTRIES; i++) {
        uintptr_t **middle = (uintptr_t **)top[i];
        for (int j = 0; middle && j < TABLE_ENTRIES; j++) {
            kfree(middle[j]);
        }
        kfree(middle);
    }
    kfree(top);
}

// Under obj->lock, as whatever takes a slot.
static void add_page(struct vobj *obj, uint64_t index, uintptr_t *slot,
                     uintptr_t paddr) {
    (void)index;
    *slot = paddr;
    obj->page_count++;
}

static void drop_page(struct vobj *obj, uint64_t index, uintptr_t *slot,
                      void *arg) {
    (void)index, (void)arg;
    clear_dirty(slot);
    pmm_unref_page(*slot & PMAP_ADDR); // private mappings may hold it still
    *slot = 0;
    obj->page_count--;
}

void vobj_put(struct vobj *obj) {
    // Drop a reference
    uint64_t flags = spin_lock_irqsave(&obj_lock);
    bool is_last = --obj->refs == 0;
    spin_unlock_irqrestore(&obj_lock, flags);
    if (!is_last) {
        return;
    }

    // The last: write back, free the pages
    if (obj->backing && obj->backing->nlink) {
        vobj_sync(obj);
    }
    for_each_page(obj, 0, drop_page, nullptr);
    free_tables(obj->root);
    kfree(obj);
}

uintptr_t vobj_find_page(struct vobj *obj, uint64_t index) {
    mutex_lock(&obj->lock);
    uintptr_t *slot = get_slot(obj, index, false);
    uintptr_t paddr = slot ? *slot & PMAP_ADDR : 0;
    mutex_unlock(&obj->lock);
    return paddr;
}

// The backing file's bytes for the page at index, as far as the file goes, into
// a zeroed page.
static int read_page(struct vobj *obj, uint64_t index, int how, void *page) {
    struct vnode *vnode = obj->backing;
    (void)how; // the readers to come have a say in it
    uint64_t offset = index * PAGE_SIZE;
    if (!vnode || offset >= vnode->size) {
        return 0;
    }
    uint64_t left = vnode->size - offset;
    long got =
        vnode_read(vnode, page, left < PAGE_SIZE ? left : PAGE_SIZE, offset);
    return got < 0 ? (int)got : 0;
}

// The missing page at index made, under obj->lock, which is let go while the
// file is read: the filesystem's own lock comes before ours on the write path.
static int make_page(struct vobj *obj, uint64_t index, int how) {
    // Get a page; read it from the file, unlocked
    mutex_unlock(&obj->lock);
    uintptr_t paddr = pmm_alloc_page(); // zeroed
    int err = paddr ? read_page(obj, index, how, phys_to_virt(paddr)) : -ENOMEM;
    mutex_lock(&obj->lock);
    if (err) {
        if (paddr) {
            pmm_free_page(paddr);
        }
        return err;
    }

    // Put it in the slot, unless someone was quicker
    uintptr_t *slot = get_slot(obj, index, true);
    if (*slot) {
        pmm_free_page(paddr);
    } else {
        add_page(obj, index, slot, paddr);
    }
    return 0;
}

int vobj_get_page(struct vobj *obj, uint64_t index, int how, uintptr_t *paddr) {
    // Find its slot; if it is empty, make the page
    mutex_lock(&obj->lock);
    uintptr_t *slot = get_slot(obj, index, true);
    int err = 0;
    if (!slot) {
        err = -ENOMEM;
    } else if (!*slot) {
        err = make_page(obj, index, how);
    }
    if (err) {
        mutex_unlock(&obj->lock);
        return err;
    }

    // Mark it dirty, hold it; give its address
    if (how & VOBJ_DIRTY) {
        set_dirty(obj, slot);
    }
    *paddr = *slot & PMAP_ADDR;
    if (how & VOBJ_HOLD) {
        pmm_ref_page(*paddr); // before anyone can drop it from the cache
    }
    mutex_unlock(&obj->lock);
    return 0;
}

// Copies chunk bytes between buf and part of a page, null for a hole.
typedef void copy_fn(uint8_t *part, char *buf, size_t chunk);

static void copy_out_or_zero(uint8_t *part, char *buf, size_t chunk) {
    if (part) {
        memcpy(buf, part, chunk);
    } else {
        memset(buf, 0, chunk);
    }
}

static void copy_out_if_present(uint8_t *part, char *buf, size_t chunk) {
    if (part) {
        memcpy(buf, part, chunk);
    }
}

static void copy_in_if_present(uint8_t *part, char *buf, size_t chunk) {
    if (part) {
        memcpy(part, buf, chunk);
    }
}

// Byte ranges, page by page, by way of copy. With create, holes become pages,
// and all of them are changed: -ENOSPC if memory runs out.
static int copy_range(struct vobj *obj, uint64_t offset, char *buf, size_t len,
                      bool create, copy_fn *copy) {
    mutex_lock(&obj->lock);
    for (size_t done = 0; done < len;) {
        // Find the page, and how much of it
        uint64_t index = (offset + done) / PAGE_SIZE;
        size_t page_start = (offset + done) % PAGE_SIZE;
        size_t page_left = PAGE_SIZE - page_start;
        size_t chunk = len - done < page_left ? len - done : page_left;
        uintptr_t *slot = get_slot(obj, index, create);

        // Make it if it is missing; it is changed now
        if (create) {
            uintptr_t paddr = slot && !*slot ? pmm_alloc_page() : 0;
            if (paddr) {
                add_page(obj, index, slot, paddr);
            }
            if (!slot || !*slot) {
                mutex_unlock(&obj->lock);
                return -ENOSPC;
            }
            set_dirty(obj, slot);
        }

        // Copy
        uint8_t *page =
            slot && *slot ? phys_to_virt(*slot & PMAP_ADDR) : nullptr;
        copy(page ? page + page_start : nullptr, buf + done, chunk);
        done += chunk;
    }
    mutex_unlock(&obj->lock);
    return 0;
}

void vobj_read(struct vobj *obj, uint64_t offset, void *buf, size_t len) {
    copy_range(obj, offset, buf, len, false, copy_out_or_zero);
}

int vobj_write(struct vobj *obj, uint64_t offset, const void *buf, size_t len) {
    return copy_range(obj, offset, (char *)buf, len, true, copy_in_if_present);
}

void vobj_read_present(struct vobj *obj, uint64_t offset, void *buf,
                       size_t len) {
    copy_range(obj, offset, buf, len, false, copy_out_if_present);
}

void vobj_write_present(struct vobj *obj, uint64_t offset, const void *buf,
                        size_t len) {
    copy_range(obj, offset, (char *)buf, len, false, copy_in_if_present);
}

void vobj_truncate(struct vobj *obj, uint64_t size) {
    // Unmap the pages past the end everywhere first, so a touch there faults,
    // and gets SIGBUS; then drop them
    mutex_lock(&obj->lock);
    uint64_t kept_count = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    unmap_pages_from(obj, kept_count);
    for_each_page(obj, kept_count, drop_page, nullptr);

    // Zero what the last page has past the end
    size_t last_len = size % PAGE_SIZE;
    uintptr_t *slot =
        last_len ? get_slot(obj, size / PAGE_SIZE, false) : nullptr;
    if (slot && *slot) {
        memset((uint8_t *)phys_to_virt(*slot & PMAP_ADDR) + last_len, 0,
               PAGE_SIZE - last_len);
    }
    mutex_unlock(&obj->lock);
}

#define SYNC_BATCH_SIZE 512

struct dirty_list {
    uint64_t *indexes;
    uintptr_t *paddrs;
    size_t count;
};

static void take_dirty_page(struct vobj *obj, uint64_t index, uintptr_t *slot,
                            void *arg) {
    (void)obj;
    struct dirty_list *list = arg;
    if ((*slot & VOBJ_DIRTY) && list->count < SYNC_BATCH_SIZE) {
        list->indexes[list->count] = index;
        list->paddrs[list->count] = *slot & PMAP_ADDR;
        list->count++;
        // held while written, whatever happens to the cache
        pmm_ref_page(*slot & PMAP_ADDR);
    }
}

// One page to the file, up to the file's end; past it there is nothing to
// write.
static int write_page(struct vnode *vnode, uint64_t index, uintptr_t paddr) {
    uint64_t offset = index * PAGE_SIZE;
    if (offset >= vnode->size) {
        return 0;
    }
    uint64_t left = vnode->size - offset;
    size_t len = left < PAGE_SIZE ? left : PAGE_SIZE;
    long written =
        vnode->fs->vops->write(vnode, phys_to_virt(paddr), len, offset);
    return written < 0 ? (int)written : 0;
}

static void mark_page_clean(struct vobj *obj, uint64_t index, uintptr_t paddr) {
    mutex_lock(&obj->lock);
    uintptr_t *slot = get_slot(obj, index, false);
    if (slot && (*slot & PMAP_ADDR) == paddr) {
        clear_dirty(slot);
    }
    mutex_unlock(&obj->lock);
}

// Written back, then clean again, unless mapped shared: then nothing says when
// it is written to next, so each sync writes it once more.
static int write_list(struct vobj *obj, const struct dirty_list *list) {
    int first_err = 0;
    for (size_t i = 0; i < list->count; i++) {
        int err = write_page(obj->backing, list->indexes[i], list->paddrs[i]);
        first_err = first_err ? first_err : err;
        if (!err && !obj->areas) {
            mark_page_clean(obj, list->indexes[i], list->paddrs[i]);
        }
    }
    return first_err;
}

// Every changed page to the file, in batches, by way of list, which has room
// for one.
static int sync_with(struct vobj *obj, struct dirty_list *list) {
    int first_err = 0;
    for (uint64_t next_index = 0;;) {
        // Note the dirty pages, holding each
        list->count = 0;
        mutex_lock(&obj->lock);
        for_each_page(obj, next_index, take_dirty_page, list);
        mutex_unlock(&obj->lock);

        // Write them; let go of them
        int err = write_list(obj, list);
        first_err = first_err ? first_err : err;
        for (size_t i = 0; i < list->count; i++) {
            pmm_unref_page(list->paddrs[i]);
        }

        // Not a full batch: it was the last
        if (list->count < SYNC_BATCH_SIZE) {
            return first_err;
        }
        next_index = list->indexes[list->count - 1] + 1;
    }
}

int vobj_sync(struct vobj *obj) {
    // Is there a file to keep? One without a name cannot be opened again
    struct vnode *vnode = obj->backing;
    if (!vnode || !vnode->fs->vops->write || !vnode->nlink) {
        return 0;
    }

    // Make room for a list of dirty pages
    struct dirty_list list = {
        .indexes = kmalloc(SYNC_BATCH_SIZE * sizeof(*list.indexes)),
        .paddrs = kmalloc(SYNC_BATCH_SIZE * sizeof(*list.paddrs))};
    int err = -ENOMEM;
    if (list.indexes && list.paddrs) {
        err = sync_with(obj, &list);
    }
    kfree(list.indexes);
    kfree(list.paddrs);
    return err;
}

// Count the areas that map it from its start: one for each attachment, even if
// mprotect split it.
int vobj_count_attachments(struct vobj *obj) {
    uint64_t flags = spin_lock_irqsave(&obj_lock);
    int count = 0;
    for (struct vm_area *area = obj->areas; area; area = area->obj_next) {
        if (area->offset == 0) {
            count++;
        }
    }
    spin_unlock_irqrestore(&obj_lock, flags);
    return count;
}
