#include <unistd.h>

#include <syscall.h>

int dup(int fd) { return (int)__check_syscall(__syscall1(SYS_dup, fd)); }

int dup2(int fd, int nfd) {
    return (int)__check_syscall(__syscall2(SYS_dup2, fd, nfd));
}

int dup3(int fd, int nfd, int flags) {
    return (int)__check_syscall(__syscall3(SYS_dup3, fd, nfd, flags));
}
