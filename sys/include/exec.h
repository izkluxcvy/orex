#pragma once

#include <stddef.h>
#include <stdint.h>

struct cred;
struct vmspace;
struct vnode;

#define EXEC_STRINGS_MAX 0x8000 // bytes of argv and envp strings
#define EXEC_ARGV_MAX    256

// argv then envp strings, back to back, NUL-terminated.
struct exec_args {
    char *buf;
    size_t len;
    int argc;
    int envc;
};

int exec_copy_kernel_args(struct exec_args *args, const char *const *argv,
                          const char *const *envp);
int exec_copy_user_args(struct exec_args *args, const char *const *uargv,
                        const char *const *uenvp);
void exec_free_args(struct exec_args *args);

struct exec_image {
    uintptr_t entry;
    uintptr_t phdrs; // where the program headers are mapped, or 0
    int phdr_count;
    uintptr_t base;        // what its addresses were moved by: 0 for ET_EXEC
    uintptr_t interp_base; // the interpreter's, for AT_BASE; 0 if none
};

#define EXEC_INTERP_MAX 256
// a position-independent program
#define EXEC_PIE_BASE    0x0000'5555'5555'4000ULL
#define EXEC_INTERP_BASE 0x0000'7f00'0000'0000ULL // the dynamic linker

// ASLR's choices for a new image, all 0 but the defaults with norandmaps on the
// command line.
struct exec_layout {
    uintptr_t pie_base, interp_base;
    uintptr_t brk_gap; // between the program's end and the break
};

// The stack and mmap tops set in vm, and the rest in l.
void exec_choose_layout(struct vmspace *vm, struct exec_layout *layout);

int exec_load(struct vmspace *vm, struct vnode *vnode, uintptr_t base,
              struct exec_image *image, char *interp, bool main);

int exec_setup_stack(struct vmspace *vm, const struct exec_args *args,
                     const struct exec_image *image, const struct cred *cred,
                     const char *path, uintptr_t *rsp);

long sys_execve(const char *upath, const char *const *uargv,
                const char *const *uenvp);
long sys_execveat(long dirfd, const char *upath, const char *const *uargv,
                  const char *const *uenvp, long flags);
