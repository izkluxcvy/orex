#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <syscall.h>

struct __DIR {
    int fd;
    size_t pos, len;
    long tell;
    char buf[4096];
    char slack[sizeof(struct dirent)];
};

ssize_t posix_getdents(int fd, void *buf, size_t size, int flags) {
    if (flags) {
        errno = EINVAL;
        return -1;
    }
    return __check_syscall(
        __syscall3(SYS_getdents64, fd, (long)buf, (long)size));
}

DIR *fdopendir(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) {
        return nullptr;
    }
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return nullptr;
    }
    DIR *d = calloc(1, sizeof(*d));
    if (!d) {
        return nullptr;
    }
    d->fd = fd;
    d->tell = lseek(fd, 0, SEEK_CUR);
    return d;
}

DIR *opendir(const char *path) {
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return nullptr;
    }
    DIR *d = fdopendir(fd);
    if (!d) {
        int saved = errno;
        close(fd);
        errno = saved;
    }
    return d;
}

int closedir(DIR *d) {
    int r = close(d->fd);
    free(d);
    return r;
}

int dirfd(DIR *d) { return d->fd; }

struct dirent *readdir(DIR *d) {
    if (d->pos >= d->len) {
        long n =
            __syscall3(SYS_getdents64, d->fd, (long)d->buf, sizeof(d->buf));
        if (n <= 0) {
            if (n < 0) {
                errno = (int)-n;
            }
            return nullptr;
        }
        d->pos = 0;
        d->len = (size_t)n;
    }
    struct dirent *de = (struct dirent *)(d->buf + d->pos);
    d->pos += de->d_reclen;
    d->tell = de->d_off;
    return de;
}

void seekdir(DIR *d, long loc) {
    lseek(d->fd, loc, SEEK_SET);
    d->pos = d->len = 0;
    d->tell = loc;
}

void rewinddir(DIR *d) { seekdir(d, 0); }

long telldir(DIR *d) { return d->tell; }

int alphasort(const struct dirent **a, const struct dirent **b) {
    return strcoll((*a)->d_name, (*b)->d_name);
}

int scandir(const char *path, struct dirent ***list,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **)) {
    DIR *d = opendir(path);
    if (!d) {
        return -1;
    }
    struct dirent **v = nullptr;
    struct dirent *de;
    size_t n = 0, cap = 0;
    int saved = errno;
    while ((de = readdir(d))) {
        if (filter && !filter(de)) {
            continue;
        }
        if (n == cap) {
            cap = cap ? 2 * cap : 16;
            struct dirent **grow = realloc(v, cap * sizeof(*v));
            if (!grow) {
                goto fail;
            }
            v = grow;
        }
        if (!(v[n] = malloc(sizeof(struct dirent)))) {
            goto fail;
        }
        memcpy(v[n], de,
               de->d_reclen < sizeof(*de) ? de->d_reclen : sizeof(*de));
        n++;
    }
    if (errno) {
        goto fail;
    }
    closedir(d);
    errno = saved;
    if (compar) {
        qsort(v, n, sizeof(*v), (int (*)(const void *, const void *))compar);
    }
    *list = v;
    return (int)n;

fail:
    saved = errno;
    while (n) {
        free(v[--n]);
    }
    free(v);
    closedir(d);
    errno = saved;
    return -1;
}
