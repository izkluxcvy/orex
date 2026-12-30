#pragma once

#include <stddef.h>
#include <stdint.h>

#include <mutex.h>

struct vnode;
struct vm_area;

// Memory that more than one mapping sees: anonymous shared memory, tmpfs
// file data, or a file's pages. It owns its pages; mappings of them
// are marked shared and never free them.
struct vobj {
    int refs;              // under obj_lock, a spinlock that all of them share
    struct vm_area *areas; // what maps it, linked by obj_next, under obj_lock
    struct mutex lock;     // the tree
    uintptr_t **root;      // 3-level tree of pages; bit 0 marks dirty
    // a page cache's file: read from, and written back to
    struct vnode *backing;
    uint64_t page_count;
};

// What vobj_get_page is to do with the page, besides finding it.
#define VOBJ_DIRTY 1 // mark it changed
#define VOBJ_HOLD  2 // reference it for the caller
// if missing, a zeroed one: it is about to be overwritten
#define VOBJ_NO_READ 4

struct vobj *vobj_create(struct vnode *backing);
struct vobj *vobj_ref(struct vobj *obj);
void vobj_put(struct vobj *obj);
void vobj_add_area(struct vobj *obj, struct vm_area *area);
void vobj_remove_area(struct vobj *obj, struct vm_area *area);

// The page at index, made if missing: read from the file, or zeroed. how is
// VOBJ_* flags.
int vobj_get_page(struct vobj *obj, uint64_t index, int how, uintptr_t *paddr);
uintptr_t vobj_find_page(struct vobj *obj, uint64_t index); // 0 if not there

// Byte copies, for tmpfs's data: a hole reads as zeros, and a write fills it.
void vobj_read(struct vobj *obj, uint64_t offset, void *buf, size_t len);
int vobj_write(struct vobj *obj, uint64_t offset, const void *buf, size_t len);
// The same for the pages that are there alone, for keeping a file and its page
// cache alike.
void vobj_read_present(struct vobj *obj, uint64_t offset, void *buf,
                       size_t len);
void vobj_write_present(struct vobj *obj, uint64_t offset, const void *buf,
                        size_t len);

void vobj_truncate(struct vobj *obj, uint64_t size);
int vobj_sync(struct vobj *obj);              // dirty pages back to the file
int vobj_count_attachments(struct vobj *obj); // areas mapping it from its start
