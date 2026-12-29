#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <syscall.h>

pid_t setsid() { return (pid_t)__check_syscall(__syscall0(SYS_setsid)); }

pid_t getsid(pid_t pid) {
    return (pid_t)__check_syscall(__syscall1(SYS_getsid, pid));
}

static int search(const char *dir, const struct stat *want, char *buf,
                  size_t size) {
    DIR *d = opendir(dir);
    if (!d) {
        return -1;
    }
    struct dirent *de;
    int found = -1;
    while ((de = readdir(d))) {
        char path[PATH_MAX];
        struct stat st;
        snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        if (de->d_name[0] != '.' && stat(path, &st) == 0 &&
            S_ISCHR(st.st_mode) && st.st_rdev == want->st_rdev &&
            st.st_ino == want->st_ino) {
            found = strlen(path) < size ? (strcpy(buf, path), 0) : ERANGE;
            break;
        }
    }
    closedir(d);
    return found;
}

int ttyname_r(int fd, char *buf, size_t size) {
    struct stat st;
    if (!isatty(fd)) {
        return errno;
    }
    if (fstat(fd, &st) != 0) {
        return errno;
    }
    int r = search("/dev/pts", &st, buf, size);
    if (r < 0) {
        r = search("/dev", &st, buf, size);
    }
    return r < 0 ? ENOTTY : r;
}

char *ttyname(int fd) {
    static char buf[32];
    int err = ttyname_r(fd, buf, sizeof(buf));
    if (err) {
        errno = err;
        return nullptr;
    }
    return buf;
}

int getentropy(void *buf, size_t n) {
    if (n > 256) {
        errno = EINVAL;
        return -1;
    }
    long r;
    do {
        r = __syscall3(SYS_getrandom, (long)buf, (long)n, 0);
    } while (r == -EINTR);
    return r == (long)n ? 0 : (int)__check_syscall(r < 0 ? r : -EIO);
}

int posix_openpt(int flags) {
    if (flags & ~(O_RDWR | O_NOCTTY | O_CLOEXEC)) {
        errno = EINVAL;
        return -1;
    }
    return open("/dev/ptmx", flags);
}

int grantpt(int fd) {
    int n;
    return ioctl(fd, TIOCGPTN, &n) ? (errno = EINVAL, -1) : 0;
}

int unlockpt(int fd) {
    int unlock = 0;
    return ioctl(fd, TIOCSPTLCK, &unlock);
}

int ptsname_r(int fd, char *buf, size_t size) {
    int n;
    if (ioctl(fd, TIOCGPTN, &n) != 0) {
        return errno == ENOTTY ? ENOTTY : errno;
    }
    return snprintf(buf, size, "/dev/pts/%d", n) < (int)size ? 0 : ERANGE;
}

char *ptsname(int fd) {
    static char buf[32];
    int err = ptsname_r(fd, buf, sizeof(buf));
    if (err) {
        errno = err;
        return NULL;
    }
    return buf;
}
