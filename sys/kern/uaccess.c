#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <proc.h>
#include <thread.h>
#include <uaccess.h>
#include <vm.h>

#include "../mm/pmm.h"
#include "pmap.h"

static bool is_user_range(const void *uaddr, size_t n) {
    if (n == 0) {
        return true; // none of it is touched
    }
    uintptr_t vaddr = (uintptr_t)uaddr;
    if (curthread->uaccess_kernel) {
        // a kernel buffer, handed to file ops as user's
        return vaddr + n >= vaddr;
    }
    return vaddr >= USER_BASE && vaddr < USER_TOP && n <= USER_TOP - vaddr;
}

// Faults the range in ahead, where a sleep is allowed.
int uaccess_fault_in(const void *uaddr, size_t n, bool write) {
    if (!is_user_range(uaddr, n)) {
        return -EFAULT;
    }
    if (curthread->uaccess_kernel && (uintptr_t)uaddr >= USER_TOP) {
        return 0;
    }
    uintptr_t end = (uintptr_t)uaddr + n;
    int access = write ? PROT_WRITE : PROT_READ;
    struct vmspace *vm = curthread->proc ? curthread->proc->vm : nullptr;
    for (uintptr_t page = page_round_down((uintptr_t)uaddr); page < end;
         page += PAGE_SIZE) {
        if (!pmap_is_user_accessible(page, 1, write) &&
            vm_fault(vm, page, access) != 0) {
            return -EFAULT;
        }
    }
    return 0;
}

int copy_from_user(void *dest, const void *usrc, size_t n) {
    if (!is_user_range(usrc, n)) {
        return -EFAULT;
    }
    return __uaccess_copy(dest, usrc, n) ? -EFAULT : 0;
}

int copy_to_user(void *udst, const void *src, size_t n) {
    if (!is_user_range(udst, n)) {
        return -EFAULT;
    }
    return __uaccess_copy(udst, src, n) ? -EFAULT : 0;
}

// A page at a time, as the bytes past the string may not be mapped.
long copy_string_from_user(char *dest, const char *usrc, size_t max_size) {
    size_t copied = 0;
    while (copied < max_size) {
        // Copy up to the end of the page
        size_t page_left = PAGE_SIZE - (uintptr_t)(usrc + copied) % PAGE_SIZE;
        size_t chunk =
            page_left < max_size - copied ? page_left : max_size - copied;
        if (copy_from_user(dest + copied, usrc + copied, chunk) != 0) {
            return -EFAULT;
        }

        // Look for the string's end in what came
        for (size_t end = copied + chunk; copied < end; copied++) {
            if (!dest[copied]) {
                return copied;
            }
        }
    }
    return -ENAMETOOLONG;
}
