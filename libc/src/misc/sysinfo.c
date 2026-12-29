#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sched.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/klog.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <ulimit.h>
#include <unistd.h>
#include <utime.h>

#include <syscall.h>

int uname(struct utsname *u) {
    return (int)__check_syscall(__syscall1(SYS_uname, (long)u));
}

int gethostname(char *name, size_t len) {
    struct utsname u;
    if (uname(&u) != 0) {
        return -1;
    }
    size_t n = strlen(u.nodename);
    if (n >= len) {
        memcpy(name, u.nodename, len);
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(name, u.nodename, n + 1);
    return 0;
}

int sethostname(const char *name, size_t len) {
    return (int)__check_syscall(
        __syscall2(SYS_sethostname, (long)name, (long)len));
}

long gethostid() {
    char name[65] = {0};
    uint32_t h = 2166136261U;
    gethostname(name, sizeof(name) - 1);
    for (char *p = name; *p; p++) {
        h = (h ^ (unsigned char)*p) * 16777619U;
    }
    return (long)(int32_t)h;
}

struct k_statfs {
    long type, bsize, blocks, bfree, bavail, files, ffree;
    int fsid[2];
    long namelen, frsize, flags, spare[4];
};

static void fill(struct statvfs *st, const struct k_statfs *k) {
    *st = (struct statvfs){
        .f_bsize = (unsigned long)k->bsize,
        .f_frsize = (unsigned long)(k->frsize ? k->frsize : k->bsize),
        .f_blocks = (fsblkcnt_t)k->blocks,
        .f_bfree = (fsblkcnt_t)k->bfree,
        .f_bavail = (fsblkcnt_t)k->bavail,
        .f_files = (fsfilcnt_t)k->files,
        .f_ffree = (fsfilcnt_t)k->ffree,
        .f_favail = (fsfilcnt_t)k->ffree,
        .f_fsid = (unsigned long)(unsigned)k->fsid[0],
        .f_flag = (unsigned long)k->flags,
        .f_namemax = (unsigned long)k->namelen};
}

int statvfs(const char *__restrict path, struct statvfs *__restrict st) {
    struct k_statfs k;
    if (__check_syscall(__syscall2(SYS_statfs, (long)path, (long)&k)) != 0) {
        return -1;
    }
    fill(st, &k);
    return 0;
}

int fstatvfs(int fd, struct statvfs *st) {
    struct k_statfs k;
    if (__check_syscall(__syscall2(SYS_fstatfs, fd, (long)&k)) != 0) {
        return -1;
    }
    fill(st, &k);
    return 0;
}

int utime(const char *path, const struct utimbuf *t) {
    struct timespec ts[2];
    if (t) {
        ts[0] = (struct timespec){t->actime, 0};
        ts[1] = (struct timespec){t->modtime, 0};
    }
    return utimensat(AT_FDCWD, path, t ? ts : nullptr, 0);
}

long ulimit(int cmd, ...) {
    struct rlimit rl;
    if (getrlimit(RLIMIT_FSIZE, &rl) != 0) {
        return -1;
    }
    if (cmd == UL_GETFSIZE) {
        return rl.rlim_cur == RLIM_INFINITY ? LONG_MAX
                                            : (long)(rl.rlim_cur / 512);
    }
    if (cmd != UL_SETFSIZE) {
        errno = EINVAL;
        return -1;
    }
    va_list ap;
    va_start(ap, cmd);
    long n = va_arg(ap, long);
    va_end(ap);
    rl.rlim_cur = n < 0 || (unsigned long)n > RLIM_INFINITY / 512
                      ? RLIM_INFINITY
                      : (rlim_t)n * 512;
    if (rl.rlim_cur > rl.rlim_max) {
        rl.rlim_max = rl.rlim_cur;
    }
    return setrlimit(RLIMIT_FSIZE, &rl) ? -1 : n;
}

/*
 * scheduling
 */

int getpriority(int which, id_t who) {
    long r = __syscall2(SYS_getpriority, which, (long)who);
    if (r < 0) {
        return (int)__check_syscall(r);
    }
    return 20 - (int)r;
}

int setpriority(int which, id_t who, int value) {
    return (int)__check_syscall(
        __syscall3(SYS_setpriority, which, (long)who, value));
}

int nice(int incr) {
    errno = 0;
    int cur = getpriority(PRIO_PROCESS, 0);
    if (cur == -1 && errno) {
        return -1;
    }
    int v = cur + incr;
    v = v < -20 ? -20 : v > 19 ? 19 : v;
    if (setpriority(PRIO_PROCESS, 0, v) != 0) {
        if (errno == EACCES) {
            errno = EPERM;
        }
        return -1;
    }
    return v;
}

int sched_getparam(pid_t pid, struct sched_param *p) {
    return (int)__check_syscall(__syscall2(SYS_sched_getparam, pid, (long)p));
}

int sched_setparam(pid_t pid, const struct sched_param *p) {
    return (int)__check_syscall(__syscall2(SYS_sched_setparam, pid, (long)p));
}

int sched_getscheduler(pid_t pid) {
    return (int)__check_syscall(__syscall1(SYS_sched_getscheduler, pid));
}

int sched_setscheduler(pid_t pid, int policy, const struct sched_param *p) {
    return (int)__check_syscall(
        __syscall3(SYS_sched_setscheduler, pid, policy, (long)p));
}

int mount(const char *src, const char *target, const char *type,
          unsigned long flags, const void *data) {
    return (int)__check_syscall(__syscall5(SYS_mount, (long)src, (long)target,
                                           (long)type, (long)flags,
                                           (long)data));
}

int umount2(const char *target, int flags) {
    return (int)__check_syscall(__syscall2(SYS_umount2, (long)target, flags));
}

int umount(const char *target) { return umount2(target, 0); }

int klogctl(int type, char *buf, int len) {
    return (int)__check_syscall(__syscall3(SYS_syslog, type, (long)buf, len));
}

int reboot(int how) {
    return (int)__check_syscall(
        __syscall3(SYS_reboot, 0xfee1dead, 672274793, (unsigned)how));
}

int __sched_cpucount(unsigned long size, const cpu_set_t *set) {
    int n = 0;
    for (unsigned long i = 0; i < size / sizeof(unsigned long); i++) {
        n += __builtin_popcountl(set->__bits[i]);
    }
    return n;
}

int sched_getaffinity(pid_t pid, unsigned long size, cpu_set_t *set) {
    long r = __syscall3(SYS_sched_getaffinity, pid, size, (long)set);
    if (r < 0) {
        return (int)__check_syscall(r);
    }
    memset((char *)set + r, 0, size - (unsigned long)r);
    return 0;
}

int sched_setaffinity(pid_t pid, unsigned long size, const cpu_set_t *set) {
    return (int)__check_syscall(
        __syscall3(SYS_sched_setaffinity, pid, size, (long)set));
}

int sched_rr_get_interval(pid_t pid, struct timespec *ts) {
    return (int)__check_syscall(
        __syscall2(SYS_sched_rr_get_interval, pid, (long)ts));
}

/*
 * memory locks
 */

int mlock(const void *addr, size_t len) {
    (void)addr, (void)len;
    return 0;
}
int munlock(const void *addr, size_t len) {
    (void)addr, (void)len;
    return 0;
}
int mlockall(int flags) {
    if (!flags || (flags & ~3)) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}
int munlockall(void) { return 0; }
