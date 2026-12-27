#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum { A_CLOSE, A_DUP2, A_OPEN, A_CHDIR, A_FCHDIR };

struct __spawn_action {
    struct __spawn_action *next;
    int kind, fd, newfd, oflag;
    mode_t mode;
    char *path;
};

/*
 * file actions
 */

int posix_spawn_file_actions_init(posix_spawn_file_actions_t *fa) {
    fa->__head = fa->__tail = nullptr;
    return 0;
}

int posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *fa) {
    for (struct __spawn_action *a = fa->__head, *n; a; a = n) {
        n = a->next;
        free(a->path);
        free(a);
    }
    fa->__head = fa->__tail = nullptr;
    return 0;
}

static bool bad_fd(int fd) { return fd < 0 || fd >= sysconf(_SC_OPEN_MAX); }

static int add(posix_spawn_file_actions_t *fa, struct __spawn_action a,
               const char *path) {
    struct __spawn_action *n = malloc(sizeof(*n));
    if (!n) {
        return ENOMEM;
    }
    *n = a;
    if (path && !(n->path = strdup(path))) {
        free(n);
        return ENOMEM;
    }
    n->next = nullptr;
    if (fa->__tail) {
        fa->__tail->next = n;
    } else {
        fa->__head = n;
    }
    fa->__tail = n;
    return 0;
}

int posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *fa, int fd) {
    return bad_fd(fd)
               ? EBADF
               : add(fa, (struct __spawn_action){.kind = A_CLOSE, .fd = fd},
                     nullptr);
}

int posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *fa, int fd,
                                     int newfd) {
    if (bad_fd(fd) || bad_fd(newfd)) {
        return EBADF;
    }
    return add(
        fa, (struct __spawn_action){.kind = A_DUP2, .fd = fd, .newfd = newfd},
        nullptr);
}

int posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *__restrict fa,
                                     int fd, const char *__restrict path,
                                     int oflag, mode_t mode) {
    if (bad_fd(fd)) {
        return EBADF;
    }
    return add(fa,
               (struct __spawn_action){
                   .kind = A_OPEN, .fd = fd, .oflag = oflag, .mode = mode},
               path);
}

int posix_spawn_file_actions_addchdir(posix_spawn_file_actions_t *__restrict fa,
                                      const char *__restrict path) {
    return add(fa, (struct __spawn_action){.kind = A_CHDIR}, path);
}

int posix_spawn_file_actions_addfchdir(posix_spawn_file_actions_t *fa, int fd) {
    return bad_fd(fd)
               ? EBADF
               : add(fa, (struct __spawn_action){.kind = A_FCHDIR, .fd = fd},
                     nullptr);
}

/*
 * attributes
 */

#define ALL_FLAGS                                                              \
    (POSIX_SPAWN_RESETIDS | POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF |    \
     POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSCHEDPARAM |                      \
     POSIX_SPAWN_SETSCHEDULER | POSIX_SPAWN_SETSID)

int posix_spawnattr_init(posix_spawnattr_t *a) {
    memset(a, 0, sizeof(*a));
    a->__policy = SCHED_OTHER;
    return 0;
}

int posix_spawnattr_destroy(posix_spawnattr_t *a) {
    (void)a;
    return 0;
}

int posix_spawnattr_getflags(const posix_spawnattr_t *__restrict a,
                             short *__restrict f) {
    *f = a->__flags;
    return 0;
}

int posix_spawnattr_setflags(posix_spawnattr_t *a, short f) {
    if (f & ~ALL_FLAGS) {
        return EINVAL;
    }
    a->__flags = f;
    return 0;
}

int posix_spawnattr_getpgroup(const posix_spawnattr_t *__restrict a,
                              pid_t *__restrict pg) {
    *pg = a->__pgroup;
    return 0;
}

int posix_spawnattr_setpgroup(posix_spawnattr_t *a, pid_t pg) {
    a->__pgroup = pg;
    return 0;
}

int posix_spawnattr_getschedparam(const posix_spawnattr_t *__restrict a,
                                  struct sched_param *__restrict p) {
    *p = a->__param;
    return 0;
}

int posix_spawnattr_setschedparam(posix_spawnattr_t *__restrict a,
                                  const struct sched_param *__restrict p) {
    a->__param = *p;
    return 0;
}

int posix_spawnattr_getschedpolicy(const posix_spawnattr_t *__restrict a,
                                   int *__restrict p) {
    *p = a->__policy;
    return 0;
}

int posix_spawnattr_setschedpolicy(posix_spawnattr_t *a, int p) {
    if (p != SCHED_OTHER && p != SCHED_FIFO && p != SCHED_RR) {
        return EINVAL;
    }
    a->__policy = p;
    return 0;
}

int posix_spawnattr_getsigdefault(const posix_spawnattr_t *__restrict a,
                                  sigset_t *__restrict s) {
    *s = a->__def;
    return 0;
}

int posix_spawnattr_setsigdefault(posix_spawnattr_t *__restrict a,
                                  const sigset_t *__restrict s) {
    a->__def = *s;
    return 0;
}

int posix_spawnattr_getsigmask(const posix_spawnattr_t *__restrict a,
                               sigset_t *__restrict s) {
    *s = a->__mask;
    return 0;
}

int posix_spawnattr_setsigmask(posix_spawnattr_t *__restrict a,
                               const sigset_t *__restrict s) {
    a->__mask = *s;
    return 0;
}

/*
 * child
 */

struct job {
    const char *path;
    const posix_spawn_file_actions_t *fa;
    const posix_spawnattr_t *attr;
    char *const *argv, *const *envp;
    const sigset_t *old_mask;
    bool search;
    int errfd;
};

[[noreturn]] static void fail(int errfd, int err) {
    while (write(errfd, &err, sizeof(err)) < 0 && errno == EINTR) {
    }
    _exit(127);
}

static void clear(struct job *j, int fd) {
    if (fd == j->errfd) {
        int moved = fcntl(j->errfd, F_DUPFD_CLOEXEC, 0);
        if (moved < 0) {
            fail(j->errfd, errno);
        }
        close(j->errfd);
        j->errfd = moved;
    }
}

static void do_actions(struct job *j) {
    for (const struct __spawn_action *a = j->fa ? j->fa->__head : nullptr; a;
         a = a->next) {
        int r = 0;
        switch (a->kind) {
        case A_CLOSE:
            clear(j, a->fd);
            if (close(a->fd) < 0 && errno != EBADF) {
                r = -1;
            }
            break;
        case A_DUP2:
            clear(j, a->newfd);
            if (a->fd == a->newfd) {
                int fl = fcntl(a->fd, F_GETFD);
                r = fl < 0 ? -1 : fcntl(a->fd, F_SETFD, fl & ~FD_CLOEXEC);
            } else {
                r = dup2(a->fd, a->newfd) < 0 ? -1 : 0;
            }
            break;
        case A_OPEN: {
            clear(j, a->fd);
            int fd = open(a->path, a->oflag, a->mode);
            if (fd < 0) {
                r = -1;
            } else if (fd != a->fd) {
                r = dup2(fd, a->fd) < 0 ? -1 : 0;
                close(fd);
            }
            break;
        }
        case A_CHDIR:
            r = chdir(a->path);
            break;
        case A_FCHDIR:
            r = fchdir(a->fd);
            break;
        }
        if (r < 0) {
            fail(j->errfd, errno);
        }
    }
}

static void exec_shell(struct job *j, const char *path) {
    int argc = 0;
    while (j->argv[argc]) {
        argc++;
    }
    const char *av[argc + 2];
    av[0] = "sh";
    av[1] = path;
    for (int i = 1; i <= argc; i++) {
        av[i + 1] = j->argv[i];
    }
    execve("/bin/sh", (char *const *)av, j->envp);
}

static int exec_search(struct job *j, const char *pathvar) {
    size_t flen = strlen(j->path);
    bool seen_eacces = false;
    if (!*j->path) {
        return ENOENT;
    }
    for (const char *p = pathvar;;) {
        size_t dlen = strcspn(p, ":");
        char buf[PATH_MAX];
        if (dlen + 1 + flen < sizeof(buf)) {
            memcpy(buf, p, dlen);
            size_t k = dlen;
            if (dlen) {
                buf[k++] = '/';
            }
            memcpy(buf + k, j->path, flen + 1);
            execve(buf, j->argv, j->envp);
            if (errno == ENOEXEC) {
                exec_shell(j, buf);
                return errno;
            }
            if (errno == EACCES) {
                seen_eacces = true;
            } else if (errno != ENOENT && errno != ENOTDIR) {
                return errno;
            }
        }
        if (!p[dlen]) {
            break;
        }
        p += dlen + 1;
    }
    return seen_eacces ? EACCES : ENOENT;
}

[[noreturn]] static void child(struct job *j, const char *pathvar) {
    const posix_spawnattr_t *at = j->attr;
    short flags = at ? at->__flags : 0;

    // Reset signal handlers to default
    for (int sig = 1; sig < NSIG; sig++) {
        struct sigaction sa;
        if (sig == SIGKILL || sig == SIGSTOP ||
            sigaction(sig, nullptr, &sa) < 0) {
            continue;
        }
        bool want_def =
            (flags & POSIX_SPAWN_SETSIGDEF) && sigismember(&at->__def, sig);
        if (want_def ||
            (sa.sa_handler != SIG_IGN && sa.sa_handler != SIG_DFL)) {
            sa.sa_handler = SIG_DFL;
            sa.sa_flags = 0;
            sigemptyset(&sa.sa_mask);
            sigaction(sig, &sa, nullptr);
        }
    }

    // Apply attributes
    if ((flags & POSIX_SPAWN_SETSID) && setsid() < 0) {
        fail(j->errfd, errno);
    }
    if ((flags & POSIX_SPAWN_SETPGROUP) && setpgid(0, at->__pgroup) < 0) {
        fail(j->errfd, errno);
    }
    if (flags & POSIX_SPAWN_SETSCHEDULER) {
        if (sched_setscheduler(0, at->__policy, &at->__param) < 0) {
            fail(j->errfd, errno);
        }
    } else if ((flags & POSIX_SPAWN_SETSCHEDPARAM) &&
               sched_setparam(0, &at->__param) < 0) {
        fail(j->errfd, errno);
    }
    if ((flags & POSIX_SPAWN_RESETIDS) &&
        (setgid(getgid()) < 0 || setuid(getuid()) < 0)) {
        fail(j->errfd, errno);
    }

    // Do file actions
    do_actions(j);

    // Set signal mask
    sigprocmask(SIG_SETMASK,
                (flags & POSIX_SPAWN_SETSIGMASK) ? &at->__mask : j->old_mask,
                nullptr);

    // Execute
    int err;
    if (j->search && !strchr(j->path, '/')) {
        err = exec_search(j, pathvar);
    } else {
        execve(j->path, j->argv, j->envp);
        err = errno;
    }
    fail(j->errfd, err);
}

static int spawn(pid_t *__restrict pidp, struct job *j) {
    // Read PATH
    const char *pathvar = getenv("PATH");
    if (!pathvar) {
        pathvar = "/bin:/usr/bin";
    }

    // Make error pipe
    int p[2], cs;
    if (pipe2(p, O_CLOEXEC) < 0) {
        return errno;
    }

    // Block cancellation and signals
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &cs);
    sigset_t all, old;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);

    // Fork
    j->old_mask = &old;
    j->errfd = p[1];
    pid_t pid = fork();
    if (pid == 0) {
        close(p[0]);
        child(j, pathvar);
    }

    // Read child error
    int err = 0;
    close(p[1]);
    if (pid < 0) {
        err = errno;
    } else {
        ssize_t k;
        while ((k = read(p[0], &err, sizeof(err))) < 0 && errno == EINTR) {
        }
        if (k == (ssize_t)sizeof(err)) {
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
        } else {
            err = 0;
            if (pidp) {
                *pidp = pid;
            }
        }
    }
    close(p[0]);

    // Restore signals and cancellation
    pthread_sigmask(SIG_SETMASK, &old, nullptr);
    pthread_setcancelstate(cs, nullptr);
    return err;
}

extern char **environ;

int posix_spawn(pid_t *__restrict pid, const char *__restrict path,
                const posix_spawn_file_actions_t *fa,
                const posix_spawnattr_t *__restrict attr,
                char *const argv[__restrict], char *const envp[__restrict]) {
    struct job j = {path,    fa,    attr, argv, envp ? envp : environ,
                    nullptr, false, -1};
    return spawn(pid, &j);
}

int posix_spawnp(pid_t *__restrict pid, const char *__restrict file,
                 const posix_spawn_file_actions_t *fa,
                 const posix_spawnattr_t *__restrict attr,
                 char *const argv[__restrict], char *const envp[__restrict]) {
    struct job j = {file,    fa,   attr, argv, envp ? envp : environ,
                    nullptr, true, -1};
    return spawn(pid, &j);
}
