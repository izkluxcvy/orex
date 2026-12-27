#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *progname;

const char *getprogname(void) {
    if (!progname) {
        extern char *__progname_full;
        const char *p = __progname_full ? __progname_full : "?";
        const char *s = strrchr(p, '/');
        progname = s ? s + 1 : p;
    }
    return progname;
}

void setprogname(const char *name) {
    const char *s = strrchr(name, '/');
    progname = s ? s + 1 : name;
}

int pledge(const char *promises, const char *execpromises) {
    (void)promises, (void)execpromises;
    return 0;
}

int unveil(const char *path, const char *permissions) {
    (void)path, (void)permissions;
    return 0;
}

int issetugid(void) { return getuid() != geteuid() || getgid() != getegid(); }

int getdtablesize(void) { return (int)sysconf(_SC_OPEN_MAX); }

int getpagesize(void) { return (int)sysconf(_SC_PAGESIZE); }

void setproctitle(const char *fmt, ...) { (void)fmt; }

void freezero(void *p, size_t n) {
    if (p) {
        memset_explicit(p, 0, n);
        free(p);
    }
}

void explicit_bzero(void *p, size_t n) { memset_explicit(p, 0, n); }

int timingsafe_bcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    unsigned char d = 0;
    for (size_t i = 0; i < n; i++) {
        d |= x[i] ^ y[i];
    }
    return d != 0;
}

void arc4random_buf(void *buf, size_t n) {
    for (size_t done = 0; done < n;) {
        size_t k = n - done > 256 ? 256 : n - done;
        if (getentropy((char *)buf + done, k) != 0) {
            abort();
        }
        done += k;
    }
}

uint32_t arc4random(void) {
    uint32_t v;
    arc4random_buf(&v, sizeof v);
    return v;
}

uint32_t arc4random_uniform(uint32_t bound) {
    if (bound < 2) {
        return 0;
    }
    uint32_t min = -bound % bound;
    for (;;) {
        uint32_t r = arc4random();
        if (r >= min) {
            return r % bound;
        }
    }
}

char *fgetln(FILE *fp, size_t *len) {

    static struct {
        FILE *fp;
        char *buf;
        size_t cap;
    } bufs[16];
    int k, slot = -1;
    for (k = 0; k < 16 && bufs[k].fp != fp; k++) {
        if (!bufs[k].fp && slot < 0) {
            slot = k;
        }
    }
    if (k == 16) {
        k = slot >= 0 ? slot : (int)((uintptr_t)fp / 64 % 16);
        bufs[k].fp = fp;
    }

    ssize_t n = getline(&bufs[k].buf, &bufs[k].cap, fp);
    if (n < 0) {
        return NULL;
    }
    *len = (size_t)n;
    return bufs[k].buf;
}

char *strsep(char **sp, const char *delim) {
    char *s = *sp;
    if (!s) {
        return NULL;
    }
    char *e = s + strcspn(s, delim);
    *sp = *e ? e + 1 : NULL;
    *e = 0;
    return s;
}

#include <strings.h>

char *strcasestr(const char *s, const char *find) {
    size_t n = strlen(find);
    for (; *s; s++) {
        if (!strncasecmp(s, find, n)) {
            return (char *)s;
        }
    }
    return n ? NULL : (char *)s;
}

void bzero(void *p, size_t n) { memset(p, 0, n); }
void bcopy(const void *src, void *dst, size_t n) { memmove(dst, src, n); }
int bcmp(const void *a, const void *b, size_t n) {
    return memcmp(a, b, n) != 0;
}

int getloadavg(double loadavg[], int n) {
    for (int i = 0; i < n && i < 3; i++) {
        loadavg[i] = 0.0;
    }
    return n < 3 ? n : 3;
}

int closefrom(int fd) {
    long max = sysconf(_SC_OPEN_MAX);
    for (long i = fd; i < (max > 0 ? max : 256); i++) {
        close((int)i);
    }
    return 0;
}

int mkstemps(char *tmpl, int n) {

    static const char set[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    size_t len = strlen(tmpl), k = 0;
    if (n < 0 || len < (size_t)n) {
        errno = EINVAL;
        return -1;
    }
    char *end = tmpl + len - n;
    while (end - k > tmpl && end[-(ptrdiff_t)k - 1] == 'X') {
        k++;
    }
    if (k < 6) {
        errno = EINVAL;
        return -1;
    }

    for (int tries = 0; tries < 100; tries++) {
        for (size_t i = 1; i <= k; i++) {
            end[-(ptrdiff_t)i] = set[arc4random_uniform(sizeof set - 1)];
        }
        int fd = open(tmpl, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0 || errno != EEXIST) {
            return fd;
        }
    }
    return -1;
}

char *mktemp(char *tmpl) {

    static const char set[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    size_t len = strlen(tmpl), k = 0;
    while (k < len && tmpl[len - k - 1] == 'X') {
        k++;
    }
    if (k < 6) {
        errno = EINVAL;
        return NULL;
    }

    for (int tries = 0; tries < 100; tries++) {
        for (size_t i = 1; i <= k; i++) {
            tmpl[len - i] = set[arc4random_uniform(sizeof set - 1)];
        }
        struct stat st;
        if (lstat(tmpl, &st) && errno == ENOENT) {
            return tmpl;
        }
    }
    errno = EEXIST;
    return NULL;
}
