#include <sys/file.h>

#include <syscall.h>

int flock(int fd, int op) {
    return (int)__check_syscall(__syscall2(SYS_flock, fd, op));
}
