#pragma once

#include <boot_info.h>

// Memory, from the loader's map: pages, the kernel's own page tables, the heap.
void mm_init(const struct boot_info *boot_info);
