#include <sys/resource.h>
#include <sys/times.h>

#include "syscall.h"

clock_t times(struct tms *buf) {
    return (clock_t)__syscall_ret(__syscall1(SYS_times, (long)buf));
}

int getrusage(int who, struct rusage *usage) {
    return (int)__syscall_ret(__syscall2(SYS_getrusage, who, (long)usage));
}

int getrlimit(int resource, struct rlimit *rlp) {
    return (int)__syscall_ret(
        __syscall4(SYS_prlimit64, 0, resource, 0, (long)rlp));
}

int setrlimit(int resource, const struct rlimit *rlp) {
    return (int)__syscall_ret(
        __syscall4(SYS_prlimit64, 0, resource, (long)rlp, 0));
}
