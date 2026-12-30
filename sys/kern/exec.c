#include <stddef.h>
#include <stdint.h>

#include <cmdline.h>
#include <cred.h>
#include <elf.h>
#include <errno.h>
#include <exec.h>
#include <kmalloc.h>
#include <memcpy.h>
#include <proc.h>
#include <random.h>
#include <resource.h>
#include <uaccess.h>
#include <vfs.h>
#include <vm.h>

#include "../mm/pmm.h"
#include "cpufunc.h"
#include "pmap.h"

#define EXEC_PHNUM_MAX 64

static bool is_bad_header(const Elf64_Ehdr *header) {
    const uint8_t *ident = header->e_ident;
    bool is_elf64 = ident[0] == ELFMAG0 && ident[1] == 'E' && ident[2] == 'L' &&
                    ident[3] == 'F' && ident[4] == ELFCLASS64;
    bool is_program = header->e_type == ET_EXEC || header->e_type == ET_DYN;
    return !is_elf64 || !is_program || header->e_machine != ELF_MACHINE ||
           header->e_phentsize != sizeof(Elf64_Phdr) ||
           header->e_phnum > EXEC_PHNUM_MAX;
}

static bool is_bad_segment(const Elf64_Phdr *segment, uint64_t file_size) {
    bool outside_file = segment->p_offset > file_size ||
                        segment->p_filesz > file_size - segment->p_offset ||
                        segment->p_filesz > segment->p_memsz;
    bool outside_user = segment->p_vaddr < USER_BASE ||
                        segment->p_vaddr >= USER_TOP ||
                        segment->p_memsz > USER_TOP - segment->p_vaddr;
    return outside_file || outside_user ||
           (segment->p_vaddr - segment->p_offset) % PAGE_SIZE != 0;
}

static int get_segment_prot(uint32_t flags) {
    return ((flags & PF_R) ? PROT_READ : 0) |
           ((flags & PF_W) ? PROT_WRITE : 0) | ((flags & PF_X) ? PROT_EXEC : 0);
}

// Page-granular chance, 2^bits pages' worth.
static uintptr_t pick_random_pages(uint64_t random, int bits) {
    return (uintptr_t)(random & ((1ull << bits) - 1)) * PAGE_SIZE;
}

void exec_choose_layout(struct vmspace *vm, struct exec_layout *layout) {
    static int disabled = -1; // not known yet
    if (disabled < 0) {
        disabled = cmdline_find("norandmaps", nullptr, 0);
    }
    uint64_t random[4] = {0};
    if (!disabled) {
        random_fill(random, sizeof random);
    }

    // Stack within 1 GiB below the top; mmap's within 512 GiB below that, above
    // the interpreter's 256 GiB; a PIE program within 1 TiB; its break 32 MiB
    // on at most.
    vm->stack_top = USER_STACK_TOP - pick_random_pages(random[0], 18);
    vm->mmap_top = vm->stack_top - USER_STACK_MAX - MMAP_GAP -
                   pick_random_pages(random[1], 27);
    layout->interp_base = EXEC_INTERP_BASE - pick_random_pages(random[2], 26);
    layout->pie_base = EXEC_PIE_BASE + pick_random_pages(random[3], 28);
    layout->brk_gap = pick_random_pages(random[3] >> 32, 13);
}

// PT_INTERP's string, a path that ends in NUL.
static int read_interp_path(struct vnode *vnode, const Elf64_Phdr *segment,
                            char *path) {
    size_t size = segment->p_filesz;
    if (size < 2 || size > EXEC_INTERP_MAX ||
        vnode_read(vnode, path, size, segment->p_offset) != (long)size ||
        path[size - 1] != '\0') {
        return -ENOEXEC;
    }
    return 0;
}

// Maps a PT_LOAD segment, its p_vaddr already moved to where it goes.
static int map_segment(struct vmspace *vm, struct vnode *vnode,
                       const Elf64_Phdr *segment) {
    if (is_bad_segment(segment, vnode->size)) {
        return -ENOEXEC;
    }
    uintptr_t start = page_round_down(segment->p_vaddr);
    uintptr_t end = page_round_up(segment->p_vaddr + segment->p_memsz);
    uintptr_t file_end = segment->p_vaddr + segment->p_filesz;
    int err = vm_map(vm, start, end, get_segment_prot(segment->p_flags), vnode,
                     segment->p_offset - (segment->p_vaddr - start), file_end);
    // -EINVAL: two segments share a page
    return err == -EINVAL ? -ENOEXEC : err;
}

// A program or its interpreter mapped: at its own addresses if ET_EXEC, else
// moved to base. interp, if not null, gets PT_INTERP's path ("" if none); main
// sets the break after it.
int exec_load(struct vmspace *vm, struct vnode *vnode, uintptr_t base,
              struct exec_image *image, char *interp, bool main) {
    // Read the headers
    Elf64_Ehdr header;
    if (vnode_read(vnode, &header, sizeof(header), 0) != sizeof(header) ||
        is_bad_header(&header)) {
        return -ENOEXEC;
    }
    size_t phdrs_size = header.e_phnum * sizeof(Elf64_Phdr);
    Elf64_Phdr *phdrs = kmalloc(phdrs_size ? phdrs_size : 1);
    if (!phdrs) {
        return -ENOMEM;
    }
    int err =
        vnode_read(vnode, phdrs, phdrs_size, header.e_phoff) == (long)phdrs_size
            ? 0
            : -ENOEXEC;

    // Go through the program headers
    uintptr_t bias = header.e_type == ET_DYN ? base : 0;
    uintptr_t program_end = 0;
    uintptr_t phdrs_vaddr = 0; // as PT_PHDR says
    // as found in a segment, for a file with no PT_PHDR
    uintptr_t phdrs_in_segment = 0;
    if (interp) {
        interp[0] = '\0';
    }
    for (int i = 0; !err && i < header.e_phnum; i++) {
        Elf64_Phdr segment = phdrs[i];
        segment.p_vaddr += bias;
        if (segment.p_type == PT_PHDR) {
            phdrs_vaddr = segment.p_vaddr;
        } else if (segment.p_type == PT_INTERP && interp) {
            err = read_interp_path(vnode, &segment, interp);
        } else if (segment.p_type == PT_LOAD && segment.p_memsz != 0) {
            err = map_segment(vm, vnode, &segment);

            // Note where it ends, and whether it holds the program headers
            uintptr_t end = page_round_up(segment.p_vaddr + segment.p_memsz);
            program_end = end > program_end ? end : program_end;
            if (header.e_phoff >= segment.p_offset &&
                header.e_phoff + phdrs_size <=
                    segment.p_offset + segment.p_filesz) {
                phdrs_in_segment =
                    segment.p_vaddr + (header.e_phoff - segment.p_offset);
            }
        }
    }
    kfree(phdrs);
    if (err) {
        return err;
    }

    // Check the entry point; say what was loaded
    uintptr_t entry = header.e_entry + bias;
    if (entry < USER_BASE || entry >= USER_TOP) {
        return -ENOEXEC;
    }
    if (main) {
        vm->brk_base = vm->brk = program_end;
    }
    image->entry = entry;
    image->phdrs = phdrs_vaddr ? phdrs_vaddr : phdrs_in_segment;
    image->phdr_count = header.e_phnum;
    image->base = bias;
    return 0;
}

static int init_args(struct exec_args *args) {
    *args = (struct exec_args){0};
    args->buf = kmalloc(EXEC_STRINGS_MAX);
    return args->buf ? 0 : -ENOMEM;
}

void exec_free_args(struct exec_args *args) {
    kfree(args->buf);
    args->buf = nullptr;
}

static int add_string(struct exec_args *args, const char *string, bool user) {
    // Check there is room left
    char *dest = args->buf + args->len;
    size_t room = EXEC_STRINGS_MAX - args->len;
    if (room == 0) {
        return -E2BIG;
    }

    // Copy it in, from the user's memory or the kernel's
    size_t len = 0;
    if (user) {
        long copied = copy_string_from_user(dest, string, room);
        if (copied < 0) {
            return copied == -ENAMETOOLONG ? -E2BIG : (int)copied;
        }
        len = copied;
    } else {
        while (string[len]) {
            len++;
        }
        if (len >= room) {
            return -E2BIG;
        }
        memcpy(dest, string, len + 1);
    }

    // Count it with its NUL
    args->len += len + 1;
    return 0;
}

static int add_strings(struct exec_args *args, const char *const *strings,
                       bool user, int *count) {
    for (*count = 0; strings; (*count)++) {
        const char *string;
        if (user) {
            if (copy_from_user(&string, &strings[*count], sizeof(string)) !=
                0) {
                return -EFAULT;
            }
        } else {
            string = strings[*count];
        }
        if (!string) {
            break;
        }
        if (*count >= EXEC_ARGV_MAX) {
            return -E2BIG;
        }
        int err = add_string(args, string, user);
        if (err) {
            return err;
        }
    }
    return 0;
}

static int copy_args(struct exec_args *args, const char *const *argv,
                     const char *const *envp, bool user) {
    int err = init_args(args);
    if (!err) {
        err = add_strings(args, argv, user, &args->argc);
    }
    if (!err) {
        err = add_strings(args, envp, user, &args->envc);
    }
    if (err) {
        exec_free_args(args);
    }
    return err;
}

int exec_copy_kernel_args(struct exec_args *args, const char *const *argv,
                          const char *const *envp) {
    return copy_args(args, argv, envp, false);
}

int exec_copy_user_args(struct exec_args *args, const char *const *uargv,
                        const char *const *uenvp) {
    return copy_args(args, uargv, uenvp, true);
}

#define STACK_MIN_SIZE (64 * 1024) // whatever RLIMIT_STACK says

#define STACK_ALIGN 16  // what the ABI asks of rsp at a program's start
#define CLOCK_TICKS 100 // times()'s ticks in a second

static uintptr_t round_down_stack(uintptr_t addr) {
    return addr & ~(uintptr_t)(STACK_ALIGN - 1);
}

// As long as RLIMIT_STACK says, within reason.
static int map_stack(struct vmspace *vm) {
    uint64_t limit = rlimit_get(RLIMIT_STACK);
    uint64_t size =
        limit < USER_STACK_MAX ? page_round_down(limit) : USER_STACK_MAX;
    size = size < STACK_MIN_SIZE ? STACK_MIN_SIZE : size;
    return vm_map(vm, vm->stack_top - size, vm->stack_top,
                  PROT_READ | PROT_WRITE, nullptr, 0, 0);
}

// Pointers to the next string_count strings of args, from *offset on, and a
// null after them. The strings are at strings in the new program's memory. How
// many words it made.
static size_t fill_pointers(uint64_t *words, int string_count,
                            const struct exec_args *args, uintptr_t strings,
                            size_t *offset) {
    for (int i = 0; i < string_count; i++) {
        words[i] = strings + *offset;
        while (args->buf[*offset]) {
            (*offset)++;
        }
        (*offset)++; // past the NUL
    }
    words[string_count] = 0;
    return (size_t)string_count + 1;
}

// From the top: AT_EXECFN's string, AT_RANDOM's bytes, argv and envp
// strings, then argc, argv[], NULL, envp[], NULL and the auxv pairs.
int exec_setup_stack(struct vmspace *vm, const struct exec_args *args,
                     const struct exec_image *image, const struct cred *cred,
                     const char *path, uintptr_t *rsp) {
    int err = map_stack(vm);
    if (err) {
        return err;
    }

    // Place the strings, from the top down
    size_t path_size = 1; // with its NUL
    while (path[path_size - 1]) {
        path_size++;
    }
    uintptr_t execfn = vm->stack_top - path_size;
    uint8_t random_bytes[16];
    random_fill(random_bytes, sizeof(random_bytes));
    uintptr_t random = round_down_stack(execfn - sizeof(random_bytes));
    uintptr_t strings = round_down_stack(random - args->len);

    // Make the auxiliary vector
    // clang-format off
    uint64_t aux[] = {
        AT_PHDR,   image->phdrs,
        AT_PHENT,  sizeof(Elf64_Phdr),
        AT_PHNUM,  image->phdr_count,
        AT_PAGESZ, PAGE_SIZE,
        AT_BASE,   image->interp_base, // 0 with no interpreter
        AT_FLAGS,  0,
        AT_ENTRY,  image->entry,
        AT_UID,    cred->ruid,
        AT_EUID,   cred->euid,
        AT_GID,    cred->rgid,
        AT_EGID,   cred->egid,
        AT_HWCAP,  cpu_hwcap(),
        AT_CLKTCK, CLOCK_TICKS,
        AT_SECURE, cred->euid != cred->ruid || cred->egid != cred->rgid,
        AT_RANDOM, random,
        AT_EXECFN, execfn,
        AT_NULL,   0,
    };
    // clang-format on

    // Place the pointers and the vector below them; make them in a buffer of
    // ours
    size_t pointer_count =
        1 + ((size_t)args->argc + 1) + ((size_t)args->envc + 1);
    size_t size = pointer_count * sizeof(uint64_t) + sizeof(aux);
    uintptr_t stack = round_down_stack(strings - size);
    uint64_t *words = kmalloc(size);
    if (!words) {
        return -ENOMEM;
    }
    size_t offset = 0;
    size_t count = 0;
    words[count++] = args->argc;
    count += fill_pointers(&words[count], args->argc, args, strings, &offset);
    count += fill_pointers(&words[count], args->envc, args, strings, &offset);
    memcpy(&words[count], aux, sizeof(aux));

    // Write it all to the new address space
    err = vm_write(vm, execfn, path, path_size);
    if (!err) {
        err = vm_write(vm, random, random_bytes, sizeof(random_bytes));
    }
    if (!err) {
        err = vm_write(vm, strings, args->buf, args->len);
    }
    if (!err) {
        err = vm_write(vm, stack, words, size);
    }
    kfree(words);

    *rsp = stack;
    return err;
}

// execveat's AT_EMPTY_PATH with "" runs dirfd's file: fexecve.
long sys_execveat(long dirfd, const char *upath, const char *const *uargv,
                  const char *const *uenvp, long flags) {
    if (flags & ~(long)(AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW)) {
        return -EINVAL;
    }
    char *path = kmalloc(PATH_MAX);
    if (!path) {
        return -ENOMEM;
    }
    long err = copy_string_from_user(path, upath, PATH_MAX);
    struct vnode *given = nullptr;
    if (err >= 0 && (dirfd != AT_FDCWD || flags)) {
        err = upath_lookup(dirfd, upath, flags, &given);
    }
    struct exec_args args;
    if (err >= 0) {
        err = exec_copy_user_args(&args, uargv, uenvp);
    }
    if (err >= 0) {
        err = proc_exec(path[0] ? path : "fexecve", given, &args);
        exec_free_args(&args);
    }
    if (given) {
        vnode_put(given);
    }
    kfree(path);
    return err < 0 ? err : 0;
}

long sys_execve(const char *upath, const char *const *uargv,
                const char *const *uenvp) {
    return sys_execveat(AT_FDCWD, upath, uargv, uenvp, 0);
}
