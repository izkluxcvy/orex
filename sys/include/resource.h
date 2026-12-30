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
#define RLIMIT_NICE    13
#define RLIMIT_RTPRIO  14
#define RLIM_NLIMITS   16

#define RLIM_INFINITY (~0ULL)

struct rlimit64 {
    uint64_t cur, max;
};

struct proc;

// The soft limit of the current process.
uint64_t rlimit_get(int which);

void rlimit_init(struct proc *proc); // the defaults, for the first process
long sys_prlimit64(long pid, long which, const struct rlimit64 *user_new,
                   struct rlimit64 *user_old);
long sys_getrlimit(long which, struct rlimit64 *user_old);
long sys_setrlimit(long which, const struct rlimit64 *user_new);
