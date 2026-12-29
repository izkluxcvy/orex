#include <unistd.h>

#include <pthread_impl.h>
#include <syscall.h>

int close(int fd) { return (int)__check_syscall(__syscall_cp1(SYS_close, fd)); }
