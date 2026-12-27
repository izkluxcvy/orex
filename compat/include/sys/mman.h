#pragma once

#include_next <sys/mman.h>

#define MADV_NORMAL        POSIX_MADV_NORMAL
#define MADV_RANDOM        POSIX_MADV_RANDOM
#define MADV_SEQUENTIAL    POSIX_MADV_SEQUENTIAL
#define MADV_WILLNEED      POSIX_MADV_WILLNEED
#define MADV_DONTNEED      POSIX_MADV_DONTNEED
#define madvise(a, n, adv) posix_madvise(a, n, adv)
#define MAP_COPY           MAP_PRIVATE
#define MAP_FILE           0
