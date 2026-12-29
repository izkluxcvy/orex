#include <unistd.h>

#include <pthread_impl.h>
#include <syscall.h>

ssize_t read(int fd, void *buf, size_t n) {
    return __check_syscall(__syscall_cp3(SYS_read, fd, (long)buf, (long)n));
}
