#include <sys/file.h>

#include <syscall.h>

int flock(int fd, int op) {
    return (int)__syscall_ret(__syscall2(SYS_flock, fd, op));
}
