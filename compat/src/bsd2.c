#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <unistd.h>
#include <wchar.h>

struct k_statfs {
    int64_t type, bsize, blocks, bfree, bavail, files, ffree;
    int32_t fsid[2];
    int64_t namelen, frsize, flags, spare[4];
};

static int convert(long r, const struct k_statfs *k, struct statfs *b) {

    if (r < 0) {
        errno = (int)-r;
        return -1;
    }

    static const struct {
        int64_t magic;
        const char *name;
    } types[] = {{0xef53, "ext2"},
                 {0x01021994, "tmpfs"},
                 {0x858458f6, "ramfs"},
                 {0x1373, "devfs"}};
    memset(b, 0, sizeof *b);
    const char *name = "unknown";
    for (size_t i = 0; i < sizeof types / sizeof *types; i++) {
        if (types[i].magic == k->type) {
            name = types[i].name;
        }
    }
    snprintf(b->f_fstypename, sizeof b->f_fstypename, "%s", name);

    b->f_flags = MNT_LOCAL | (k->flags & 1 ? MNT_RDONLY : 0);
    b->f_bsize = (uint32_t)k->bsize, b->f_iosize = (uint32_t)k->bsize;
    b->f_blocks = (uint64_t)k->blocks, b->f_bfree = (uint64_t)k->bfree,
    b->f_bavail = k->bavail;
    b->f_files = (uint64_t)k->files, b->f_ffree = (uint64_t)k->ffree,
    b->f_favail = k->ffree;
    b->f_fsid.val[0] = k->fsid[0], b->f_fsid.val[1] = k->fsid[1];
    return 0;
}

int statfs(const char *path, struct statfs *buf) {
    struct k_statfs k;
    return convert(syscall(137, path, &k) < 0 ? -errno : 0, &k, buf);
}

int fstatfs(int fd, struct statfs *buf) {
    struct k_statfs k;
    return convert(syscall(138, fd, &k) < 0 ? -errno : 0, &k, buf);
}

const char *const sys_signame[65] = {
    [0] = "Signal 0", [1] = "hup",   [2] = "int",     [3] = "quit",
    [4] = "ill",      [5] = "trap",  [6] = "abrt",    [7] = "bus",
    [8] = "fpe",      [9] = "kill",  [10] = "usr1",   [11] = "segv",
    [12] = "usr2",    [13] = "pipe", [14] = "alrm",   [15] = "term",
    [16] = "stkflt",  [17] = "chld", [18] = "cont",   [19] = "stop",
    [20] = "tstp",    [21] = "ttin", [22] = "ttou",   [23] = "urg",
    [24] = "xcpu",    [25] = "xfsz", [26] = "vtalrm", [27] = "prof",
    [28] = "winch",   [29] = "io",   [30] = "pwr",    [31] = "sys"};
const char *const sys_siglist[65] = {[0] = "Signal 0",
                                     [1] = "Hangup",
                                     [2] = "Interrupt",
                                     [3] = "Quit",
                                     [4] = "Illegal instruction",
                                     [5] = "Trace/BPT trap",
                                     [6] = "Abort trap",
                                     [7] = "Bus error",
                                     [8] = "Floating point exception",
                                     [9] = "Killed",
                                     [10] = "User defined signal 1",
                                     [11] = "Segmentation fault",
                                     [12] = "User defined signal 2",
                                     [13] = "Broken pipe",
                                     [14] = "Alarm clock",
                                     [15] = "Terminated",
                                     [17] = "Child exited",
                                     [18] = "Continued",
                                     [19] = "Suspended (signal)",
                                     [20] = "Suspended",
                                     [21] = "Stopped (tty input)",
                                     [22] = "Stopped (tty output)",
                                     [23] = "Urgent I/O condition",
                                     [24] = "Cputime limit exceeded",
                                     [25] = "Filesize limit exceeded",
                                     [26] = "Virtual timer expired",
                                     [27] = "Profiling timer expired",
                                     [28] = "Window size changes",
                                     [29] = "I/O possible",
                                     [31] = "Bad system call"};

wchar_t *fgetwln(FILE *fp, size_t *len) {

    static struct {
        FILE *fp;
        wchar_t *buf;
        size_t cap;
    } bufs[8];
    int k = 0;
    while (k < 8 && bufs[k].fp && bufs[k].fp != fp) {
        k++;
    }
    if (k == 8) {
        k = (int)((uintptr_t)fp / 64 % 8);
    }
    bufs[k].fp = fp;
    size_t n = 0;

    wint_t c;
    while ((c = fgetwc(fp)) != WEOF) {
        if (n + 1 >= bufs[k].cap) {
            size_t cap = bufs[k].cap ? 2 * bufs[k].cap : 128;
            wchar_t *b = realloc(bufs[k].buf, cap * sizeof *b);
            if (!b) {
                return NULL;
            }
            bufs[k].buf = b, bufs[k].cap = cap;
        }
        bufs[k].buf[n++] = (wchar_t)c;
        if (c == '\n') {
            break;
        }
    }

    if (!n) {
        return NULL;
    }
    *len = n;
    return bufs[k].buf;
}

int sysctl(const int *name, unsigned namelen, void *old, size_t *oldlen,
           void *new, size_t newlen) {
    (void)name, (void)namelen, (void)old, (void)oldlen, (void)new, (void)newlen;
    errno = EOPNOTSUPP;
    return -1;
}

int pathconfat(int fd, const char *path, int name, int flag) {
    (void)flag;
    if (fd == -100 || path[0] == '/') {
        return (int)pathconf(path, name);
    }
    int pfd = openat(fd, path, 0);
    if (pfd < 0) {
        return -1;
    }
    long v = fpathconf(pfd, name);
    close(pfd);
    return (int)v;
}

#include <grp.h>
#include <pwd.h>

int setpassent(int stayopen) {
    (void)stayopen;
    setpwent();
    return 1;
}

int setgroupent(int stayopen) {
    (void)stayopen;
    setgrent();
    return 1;
}
