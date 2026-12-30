#pragma once

#include <stddef.h>

// What __uaccess_copy leaves undone: 0, unless the user side faulted.
size_t __uaccess_copy(void *dest, const void *src, size_t n);
extern const char __uaccess_begin[], __uaccess_end[], __uaccess_fixup[];

// Faults a range in, so that what is wrong with it is known before anything is
// done.
int uaccess_fault_in(const void *uaddr, size_t n, bool write);

// 0, or -EFAULT if the user's side is not all there to read or write.
int copy_from_user(void *dest, const void *usrc, size_t n);
int copy_to_user(void *udst, const void *src, size_t n);

// A string, its length; -EFAULT, or -ENAMETOOLONG if it does not end within
// max.
long copy_string_from_user(char *dest, const char *usrc, size_t max_size);
