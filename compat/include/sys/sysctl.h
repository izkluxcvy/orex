#pragma once

#include <stddef.h>

#define CTL_KERN     1
#define CTL_HW       6
#define HW_NCPU      3
#define HW_PAGESIZE  7
#define HW_PHYSMEM64 19
#define HW_USERMEM64 20
#define KERN_ARGMAX  8

int sysctl(const int *name, unsigned namelen, void *old, size_t *oldlen,
           void *new, size_t newlen);
