#pragma once

#include <stdint.h>

#define RLIMIT_CPU     0
#define RLIMIT_FSIZE   1
#define RLIMIT_DATA    2
#define RLIMIT_STACK   3
#define RLIMIT_CORE    4
#define RLIMIT_RSS     5
#define RLIMIT_NPROC   6
#define RLIMIT_NOFILE  7
#define RLIMIT_MEMLOCK 8
#define RLIMIT_AS      9
#define RLIM_NLIMITS   16

#define RLIM_INFINITY (~0ULL)

struct rlimit64 {
    uint64_t cur, max;
};

struct proc;

uint64_t rlimit_cur(int which);

void rlimit_init(struct proc *p);
long sys_prlimit64(long pid, long which, const struct rlimit64 *unew,
                   struct rlimit64 *uold);
