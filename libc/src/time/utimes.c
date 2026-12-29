#include <fcntl.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/time.h>

#include <syscall.h>

int utimensat(int dirfd, const char *path, const struct timespec times[2],
              int flags) {
    return (int)__check_syscall(
        __syscall4(SYS_utimensat, dirfd, (long)path, (long)times, flags));
}

int futimens(int fd, const struct timespec times[2]) {
    return utimensat(fd, nullptr, times, 0);
}

int utimes(const char *path, const struct timeval tv[2]) {
    struct timespec ts[2];
    if (tv) {
        for (int i = 0; i < 2; i++) {
            ts[i] = (struct timespec){tv[i].tv_sec, tv[i].tv_usec * 1000};
        }
    }
    return utimensat(AT_FDCWD, path, tv ? ts : nullptr, 0);
}
