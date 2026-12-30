#pragma once

#include <stddef.h>
#include <stdint.h>

#include <mutex.h>

struct pmap;
struct vnode;
struct vobj;

#define PROT_NONE  0
#define PROT_READ  1
#define PROT_WRITE 2
#define PROT_EXEC  4

#define MAP_SHARED    0x01
#define MAP_PRIVATE   0x02
#define MAP_FIXED     0x10
#define MAP_ANONYMOUS 0x20

#define MS_ASYNC      1
#define MS_INVALIDATE 2
#define MS_SYNC       4

#define USER_STACK_MAX (8UL << 20)
#define MMAP_GAP       (1UL << 20) // below the stack, however big it grows

struct vm_area {
    uintptr_t start, end; // page aligned
    int prot;
    struct vnode *vnode;      // null for anonymous memory
    uint64_t offset;          // file offset of start
    uintptr_t file_end;       // address where the file's bytes stop
    struct vobj *obj;         // MAP_SHARED: whose pages these are
    struct vmspace *vm;       // its space, for obj to unmap pages from
    struct vm_area *obj_next; // obj's other areas
    int max_prot;             // what mprotect may give it, from the fd
    struct vm_area *next;
};

// The lock is for its threads; faults take it too.
struct vmspace {
    struct mutex lock;
    struct pmap *pmap;
    struct vm_area *areas; // sorted, disjoint
    uintptr_t brk_base, brk;
    // where exec put them; mmap's go down from mmap_top
    uintptr_t stack_top, mmap_top;
};

struct vmspace *vm_create();
void vm_destroy(struct vmspace *vm); // must not be active
void vm_clear(struct vmspace *vm);
int vm_copy(struct vmspace *dest, struct vmspace *src);

int vm_map(struct vmspace *vm, uintptr_t start, uintptr_t end, int prot,
           struct vnode *vnode, uint64_t offset, uintptr_t file_end);
int vm_unmap(struct vmspace *vm, uintptr_t start, uintptr_t end);

// For futexes: where addr is, as something every process mapping it agrees
// on. Shared memory gives its object and offset; the rest, vm and addr.
void vm_get_futex_key(struct vmspace *vm, uintptr_t addr, bool private,
                      void **space, uint64_t *offset);

// -EFAULT where nothing is mapped, -EACCES where the protection says no.
int vm_fault(struct vmspace *vm, uintptr_t vaddr, int access);
int vm_prefault(struct vmspace *vm, uintptr_t vaddr, size_t len, int access);

int vm_write(struct vmspace *vm, uintptr_t vaddr, const void *src, size_t len);

long vm_attach(struct vobj *object, uintptr_t addr, size_t len, int prot,
               bool replaces);
int vm_detach(uintptr_t addr, bool (*is_ours)(struct vobj *object),
              struct vobj **detached);

long sys_mmap(uintptr_t addr, size_t len, long prot, long flags, long fd,
              long offset);
long sys_munmap(uintptr_t addr, size_t len);
long sys_mprotect(uintptr_t addr, size_t len, long prot);
long sys_brk(uintptr_t addr);
long sys_msync(uintptr_t addr, size_t len, long flags);
