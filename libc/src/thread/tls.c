#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>

#include "libc.h"
#include "pthread_impl.h"
#include "syscall.h"
#include "tcb.h"

// Thread-local storage, x86-64's variant II: each module's block below the
// thread pointer, the program's nearest, as its linker assumed. The modules
// there at start are in every thread's area; those dlopen adds later get a
// block per thread when first asked for.

struct phdr {
    uint32_t p_type, p_flags;
    uint64_t p_offset;
    uintptr_t p_vaddr, p_paddr;
    uint64_t p_filesz, p_memsz, p_align;
};

#define PT_TLS      7
#define ARCH_SET_FS 0x1002

struct tls_module __tls_modules[TLS_MODULES_MAX];
// all, and those in every thread's area
size_t __tls_module_count, __tls_static_count;
size_t __tls_size, __tls_align = _Alignof(struct pthread);
static volatile int modules_lock;

static size_t round_up(size_t size, size_t unit) {
    return (size + unit - 1) & ~(unit - 1);
}

size_t __tls_get_area_size() {
    return __tls_size + __tls_align + sizeof(struct pthread);
}

// One more module in the static area, below the others; its module id.
size_t __tls_add_static(const void *image, size_t image_size, size_t size,
                        size_t align) {
    align = align ? align : 1;
    if (__tls_module_count == TLS_MODULES_MAX) {
        return 0;
    }
    size_t offset = round_up(__tls_size + size, align);
    __tls_size = offset;
    __tls_modules[__tls_module_count] =
        (struct tls_module){image, image_size, size, align, offset};
    __tls_align = align > __tls_align ? align : __tls_align;
    __tls_static_count = ++__tls_module_count;
    return __tls_module_count;
}

// A module dlopen brought: its block per thread made when first used; its id, 0
// if none left.
size_t __tls_add_dynamic(const void *image, size_t image_size, size_t size,
                         size_t align) {
    __lock(&modules_lock);
    size_t id = 0;
    if (__tls_module_count < TLS_MODULES_MAX) {
        __tls_modules[__tls_module_count] =
            (struct tls_module){image, image_size, size, align ? align : 1, 0};
        id = ++__tls_module_count;
    }
    __unlock(&modules_lock);
    return id;
}

// area must be zeroed, as fresh mmap memory is.
__attribute__((no_stack_protector)) struct pthread *__tls_place(void *area,
                                                                size_t size) {
    uintptr_t top = (uintptr_t)area + size - sizeof(struct pthread);
    uintptr_t tp = top & ~(__tls_align - 1);
    for (size_t i = 0; i < __tls_static_count; i++) {
        const struct tls_module *module = &__tls_modules[i];
        if (module->image_size) {
            memcpy((char *)tp - module->offset, module->image,
                   module->image_size);
        }
    }
    struct pthread *self = SELF_FROM_TP(tp);
    self->tcb.self = &self->tcb;
    return self;
}

// A static program's one module is its own PT_TLS; a dynamic one's were given
// by the dynamic linker already.
__attribute__((no_stack_protector)) static void add_program_tls() {
    const struct phdr *segments = (const struct phdr *)__getauxval(AT_PHDR);
    size_t segment_count = segments ? __getauxval(AT_PHNUM) : 0;
    for (size_t i = 0; i < segment_count; i++) {
        const struct phdr *segment = &segments[i];
        if (segment->p_type == PT_TLS) {
            __tls_add_static((const void *)segment->p_vaddr, segment->p_filesz,
                             segment->p_memsz, segment->p_align);
        }
    }
}

// Runs before errno exists, so failures go straight out.
__attribute__((no_stack_protector)) void __init_tls() {
    // Find the program's TLS segment
    if (!__tls_module_count) {
        add_program_tls();
    }

    // Map the area; place the thread there
    size_t size = __tls_get_area_size();
    long base = __syscall6(SYS_mmap, 0, size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base < 0) {
        __syscall1(SYS_exit_group, 127);
    }
    struct pthread *self = __tls_place((void *)base, size);
    self->map_base = (void *)base;
    self->map_size = size;

    // A zero low byte stops string overflows from reading the canary out.
    const uintptr_t *random = (const uintptr_t *)__getauxval(AT_RANDOM);
    if (random) {
        self->tcb.stack_guard = random[0] & ~(uintptr_t)0xff;
        __stack_chk_guard = self->tcb.stack_guard;
        self->tcb.pointer_guard = random[1];
    }

    // Set the thread pointer; get our tid
    if (__set_tp(TP_FROM_SELF(self)) != 0) {
        __syscall1(SYS_exit_group, 127);
    }
    self->tid = __syscall1(SYS_set_tid_address, (long)&self->tid);
    __pthread_init_robust(self);
}
