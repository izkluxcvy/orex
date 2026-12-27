#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <libc.h>
#include <syscall.h>

static int mask_one(int how, int sig) {
    sigset_t set;
    sigemptyset(&set);
    if (sigaddset(&set, sig) != 0) {
        return -1;
    }
    return sigprocmask(how, &set, NULL);
}

int sighold(int sig) { return mask_one(SIG_BLOCK, sig); }
int sigrelse(int sig) { return mask_one(SIG_UNBLOCK, sig); }

int sigignore(int sig) {
    struct sigaction sa = {.sa_handler = SIG_IGN};
    return sigaction(sig, &sa, NULL);
}

int sigpause(int sig) {
    sigset_t set;
    sigprocmask(SIG_BLOCK, NULL, &set);
    if (sigdelset(&set, sig) != 0) {
        return -1;
    }
    return sigsuspend(&set);
}

int siginterrupt(int sig, int flag) {
    struct sigaction sa;
    if (sigaction(sig, NULL, &sa) != 0) {
        return -1;
    }
    sa.sa_flags = flag ? sa.sa_flags & ~SA_RESTART : sa.sa_flags | SA_RESTART;
    return sigaction(sig, &sa, NULL);
}

void (*sigset(int sig, void (*disp)(int)))(int) {
    sigset_t one, old;
    sigemptyset(&one);
    if (sigaddset(&one, sig) != 0) {
        return SIG_ERR;
    }
    struct sigaction sa, prev;
    if (sigaction(sig, NULL, &prev) != 0) {
        return SIG_ERR;
    }
    sigprocmask(SIG_BLOCK, NULL, &old);
    void (*was)(int) = sigismember(&old, sig) ? SIG_HOLD : prev.sa_handler;
    if (disp == SIG_HOLD) {
        sigprocmask(SIG_BLOCK, &one, NULL);
        return was;
    }
    sa = (struct sigaction){.sa_handler = disp};
    if (sigaction(sig, &sa, NULL) != 0) {
        return SIG_ERR;
    }
    sigprocmask(SIG_UNBLOCK, &one, NULL);
    return was;
}

int readdir_r(DIR *__restrict d, struct dirent *__restrict entry,
              struct dirent **__restrict result) {
    int saved = errno;
    errno = 0;
    struct dirent *e = readdir(d);
    if (!e && errno) {
        return errno;
    }
    errno = saved;
    if (e) {
        memcpy(entry, e, sizeof(*entry));
    }
    *result = e ? entry : NULL;
    return 0;
}

int posix_fallocate(int fd, off_t off, off_t len) {
    struct stat st;
    if (off < 0 || len <= 0) {
        return EINVAL;
    }
    if (fstat(fd, &st) != 0) {
        return errno;
    }
    if (S_ISFIFO(st.st_mode)) {
        return ESPIPE;
    }
    if (!S_ISREG(st.st_mode)) {
        return ENODEV;
    }
    int fl = fcntl(fd, F_GETFL);
    if ((fl & O_ACCMODE) == O_RDONLY) {
        return EBADF;
    }
    if (off > LLONG_MAX - len) {
        return EFBIG;
    }
    if (off + len > st.st_size && ftruncate(fd, off + len) != 0) {
        return errno;
    }
    return 0;
}

char *tempnam(const char *dir, const char *pfx) {
    const char *env = getenv("TMPDIR");
    struct stat st;
    const char *d = env && stat(env, &st) == 0 && S_ISDIR(st.st_mode) ? env
                    : dir && stat(dir, &st) == 0 && S_ISDIR(st.st_mode)
                        ? dir
                        : P_tmpdir;
    char pre[6] = "tmp.";
    if (pfx) {
        snprintf(pre, sizeof(pre), "%s", pfx);
    }
    for (int tries = 0; tries < 100; tries++) {
        char name[PATH_MAX];
        uint64_t r = __random_u64();
        snprintf(name, sizeof(name), "%s/%s%06lx", d, pre,
                 (unsigned long)(r & 0xffffff));
        if (access(name, F_OK) != 0 && errno == ENOENT) {
            return strdup(name);
        }
    }
    return NULL;
}

int fexecve(int fd, char *const argv[], char *const envp[]) {
    return (int)__syscall_ret(__syscall5(SYS_execveat, fd, (long)"", (long)argv,
                                         (long)envp, AT_EMPTY_PATH));
}

int posix_close(int fd, int flag) {
    if (flag & ~POSIX_CLOSE_RESTART) {
        errno = EINVAL;
        return -1;
    }
    return close(fd);
}

int usleep(unsigned usec) {
    struct timespec ts = {usec / 1000000, (long)(usec % 1000000) * 1000};
    return nanosleep(&ts, NULL);
}

int getdate_err;

struct tm *getdate(const char *s) {
    static struct tm tm;
    const char *path = getenv("DATEMSK");
    if (!path || !*path) {
        getdate_err = 1;
        return NULL;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        getdate_err = 3;
        return NULL;
    }
    if (!S_ISREG(st.st_mode)) {
        getdate_err = 4;
        return NULL;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        getdate_err = 2;
        return NULL;
    }
    char line[512];
    int found = 0;
    while (!found && fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = '\0';
        struct tm t = {.tm_mday = -1,
                       .tm_mon = -1,
                       .tm_year = -1,
                       .tm_wday = -1,
                       .tm_hour = -1};
        char *end = strptime(s, line, &t);
        if (!end || *end) {
            continue;
        }

        time_t now = time(NULL);
        struct tm cur;
        localtime_r(&now, &cur);
        if (t.tm_year < 0) {
            t.tm_year = cur.tm_year;
        }
        if (t.tm_mon < 0) {
            t.tm_mon = cur.tm_mon;
        }
        if (t.tm_mday < 0) {
            t.tm_mday = cur.tm_mday;
        }
        if (t.tm_hour < 0) {
            t.tm_hour = t.tm_min = t.tm_sec = 0;
        }
        t.tm_isdst = -1;
        if (mktime(&t) == (time_t)-1) {
            fclose(f);
            getdate_err = 8;
            return NULL;
        }
        tm = t;
        found = 1;
    }
    int err = ferror(f);
    fclose(f);
    if (!found) {
        getdate_err = err ? 5 : 7;
        return NULL;
    }
    return &tm;
}

char *getpass(const char *prompt) {
    static char buf[128];
    int fd = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC), own = fd >= 0;
    if (!own) {
        fd = STDIN_FILENO;
    }
    struct termios old, quiet;
    int tty = tcgetattr(fd, &old) == 0;
    if (tty) {
        quiet = old;
        quiet.c_lflag &= ~(tcflag_t)(ECHO | ISIG);
        quiet.c_lflag |= ICANON;
        tcsetattr(fd, TCSAFLUSH, &quiet);
    }
    dprintf(own ? fd : STDERR_FILENO, "%s", prompt);
    size_t n = 0;
    char c;
    long r;
    while ((r = read(fd, &c, 1)) == 1 && c != '\n') {
        if (n < sizeof buf - 1) {
            buf[n++] = c;
        }
    }
    buf[n] = 0;
    if (tty) {
        tcsetattr(fd, TCSAFLUSH, &old);
        dprintf(own ? fd : STDERR_FILENO, "\n");
    }
    if (own) {
        close(fd);
    }
    return r < 0 ? NULL : buf;
}
