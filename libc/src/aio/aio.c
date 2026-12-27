#include <aio.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <pthread_impl.h>
#include <syscall.h>

#define SI_ASYNCIO         (-4)
#define FUTEX_WAIT_PRIVATE 128
#define OP_FSYNC           3
#define OP_DSYNC           4

struct job {
    struct aiocb *cb;
    int op, fd;
    struct sigevent sev;
    struct job *next;
};

static struct job *jobs;
static pthread_mutex_t jobs_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int done_seq;

static void notify(const struct sigevent *sev) {
    if (sev->sigev_notify == SIGEV_SIGNAL) {
        siginfo_t si;
        memset(&si, 0, sizeof(si));
        si.si_signo = sev->sigev_signo;
        si.si_code = SI_ASYNCIO;
        si.si_value = sev->sigev_value;
        __syscall3(SYS_rt_sigqueueinfo, getpid(), sev->sigev_signo, (long)&si);
    } else if (sev->sigev_notify == SIGEV_THREAD) {
        sev->sigev_notify_function(sev->sigev_value);
    }
}

static void completed() {
    __atomic_add_fetch(&done_seq, 1, __ATOMIC_RELEASE);
    __syscall3(SYS_futex, (long)&done_seq, FUTEX_WAKE_PRIVATE, INT_MAX);
}

static ssize_t run(struct job *j) {
    struct aiocb *cb = j->cb;
    void *buf = (void *)cb->aio_buf;
    ssize_t r;
    switch (j->op) {
    case LIO_READ:
        r = pread(j->fd, buf, cb->aio_nbytes, cb->aio_offset);
        if (r < 0 && errno == ESPIPE) {
            r = read(j->fd, buf, cb->aio_nbytes);
        }
        return r;
    case LIO_WRITE: {
        int fl = fcntl(j->fd, F_GETFL);
        if (fl >= 0 && (fl & O_APPEND)) {
            return write(j->fd, buf, cb->aio_nbytes);
        }
        r = pwrite(j->fd, buf, cb->aio_nbytes, cb->aio_offset);
        if (r < 0 && errno == ESPIPE) {
            r = write(j->fd, buf, cb->aio_nbytes);
        }
        return r;
    }
    case OP_DSYNC:
        return fdatasync(j->fd);
    default:
        return fsync(j->fd);
    }
}

static void *worker(void *arg) {
    struct job *j = arg;
    ssize_t r = run(j);
    int e = r < 0 ? errno : 0;
    pthread_mutex_lock(&jobs_lock);
    for (struct job **pp = &jobs; *pp; pp = &(*pp)->next) {
        if (*pp == j) {
            *pp = j->next;
            break;
        }
    }
    pthread_mutex_unlock(&jobs_lock);
    j->cb->__ret = r;
    __atomic_store_n(&j->cb->__err, e, __ATOMIC_RELEASE);
    completed();
    notify(&j->sev);
    free(j);
    return nullptr;
}

static int submit(struct aiocb *cb, int op) {
    int fl = fcntl(cb->aio_fildes, F_GETFL);
    if (fl < 0) {
        return -1;
    }
    int acc = fl & O_ACCMODE;
    if ((op == LIO_READ && acc == O_WRONLY) ||
        (op == LIO_WRITE && acc == O_RDONLY)) {
        errno = EBADF;
        return -1;
    }
    if ((op == LIO_READ || op == LIO_WRITE) && cb->aio_offset < 0) {
        errno = EINVAL;
        return -1;
    }
    struct job *j = malloc(sizeof(*j));
    if (!j) {
        errno = EAGAIN;
        return -1;
    }
    *j = (struct job){cb, op, cb->aio_fildes, cb->aio_sigevent, nullptr};
    cb->__err = EINPROGRESS;
    cb->__ret = 0;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 65536);
    sigset_t all, old;
    sigfillset(&all);
    __syscall4(SYS_rt_sigprocmask, SIG_BLOCK, (long)&all, (long)&old,
               sizeof(old));
    pthread_mutex_lock(&jobs_lock);
    j->next = jobs;
    jobs = j;
    pthread_t t;
    int e = pthread_create(&t, &a, worker, j);
    if (e) {
        jobs = j->next;
    }
    pthread_mutex_unlock(&jobs_lock);
    __syscall4(SYS_rt_sigprocmask, SIG_SETMASK, (long)&old, 0, sizeof(old));
    if (e) {
        free(j);
        cb->__err = EAGAIN;
        errno = EAGAIN;
        return -1;
    }
    return 0;
}

int aio_read(struct aiocb *cb) { return submit(cb, LIO_READ); }
int aio_write(struct aiocb *cb) { return submit(cb, LIO_WRITE); }

int aio_fsync(int op, struct aiocb *cb) {
    if (op != O_SYNC && op != O_DSYNC) {
        errno = EINVAL;
        return -1;
    }
    return submit(cb, op == O_DSYNC ? OP_DSYNC : OP_FSYNC);
}

int aio_error(const struct aiocb *cb) {
    return __atomic_load_n(&cb->__err, __ATOMIC_ACQUIRE);
}

ssize_t aio_return(struct aiocb *cb) {
    int e = aio_error(cb);
    if (e == EINPROGRESS) {
        errno = EINVAL;
        return -1;
    }
    if (e) {
        errno = e;
    }
    return cb->__ret;
}

static int any_done(const struct aiocb *const list[], int n) {
    for (int i = 0; i < n; i++) {
        if (list[i] && aio_error(list[i]) != EINPROGRESS) {
            return 1;
        }
    }
    return 0;
}

static int all_done(struct aiocb *const list[], int n) {
    for (int i = 0; i < n; i++) {
        if (list[i] && list[i]->aio_lio_opcode != LIO_NOP &&
            aio_error(list[i]) == EINPROGRESS) {
            return 0;
        }
    }
    return 1;
}

static int wait_seq(int seen, const struct timespec *deadline) {
    struct timespec left, *lp = nullptr;
    if (deadline) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        left.tv_sec = deadline->tv_sec - now.tv_sec;
        left.tv_nsec = deadline->tv_nsec - now.tv_nsec;
        if (left.tv_nsec < 0) {
            left.tv_nsec += 1'000'000'000;
            left.tv_sec--;
        }
        if (left.tv_sec < 0) {
            return ETIMEDOUT;
        }
        lp = &left;
    }
    long r = __syscall_cp(SYS_futex, (long)&done_seq, FUTEX_WAIT_PRIVATE, seen,
                          (long)lp, 0, 0);
    return r == -ETIMEDOUT ? ETIMEDOUT : r == -EINTR ? EINTR : 0;
}

int aio_suspend(const struct aiocb *const list[], int n,
                const struct timespec *timeout) {
    struct timespec deadline;
    if (timeout) {
        if (timeout->tv_nsec < 0 || timeout->tv_nsec >= 1'000'000'000) {
            errno = EINVAL;
            return -1;
        }
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        deadline.tv_sec += timeout->tv_sec;
        deadline.tv_nsec += timeout->tv_nsec;
        if (deadline.tv_nsec >= 1'000'000'000) {
            deadline.tv_nsec -= 1'000'000'000;
            deadline.tv_sec++;
        }
    }
    while (1) {
        int seen = __atomic_load_n(&done_seq, __ATOMIC_ACQUIRE);
        if (any_done(list, n)) {
            return 0;
        }
        int e = wait_seq(seen, timeout ? &deadline : nullptr);
        if (e == ETIMEDOUT) {
            errno = EAGAIN;
            return -1;
        }
        if (e == EINTR && !any_done(list, n)) {
            errno = EINTR;
            return -1;
        }
    }
}

int aio_cancel(int fd, struct aiocb *cb) {
    if (fcntl(fd, F_GETFL) < 0) {
        return -1;
    }
    if (cb && cb->aio_fildes != fd) {
        errno = EINVAL;
        return -1;
    }
    if (cb) {
        return aio_error(cb) == EINPROGRESS ? AIO_NOTCANCELED : AIO_ALLDONE;
    }
    pthread_mutex_lock(&jobs_lock);
    int busy = 0;
    for (struct job *j = jobs; j; j = j->next) {
        busy |= j->fd == fd;
    }
    pthread_mutex_unlock(&jobs_lock);
    return busy ? AIO_NOTCANCELED : AIO_ALLDONE;
}

struct lio_waiter {
    struct aiocb **list;
    int n;
    struct sigevent sev;
};

static void *lio_wait_main(void *arg) {
    struct lio_waiter *w = arg;
    while (1) {
        int seen = __atomic_load_n(&done_seq, __ATOMIC_ACQUIRE);
        if (all_done(w->list, w->n)) {
            break;
        }
        wait_seq(seen, nullptr);
    }
    notify(&w->sev);
    free(w);
    return nullptr;
}

int lio_listio(int mode, struct aiocb *__restrict const list[__restrict], int n,
               struct sigevent *__restrict sev) {
    if ((mode != LIO_WAIT && mode != LIO_NOWAIT) || n < 0 ||
        n > sysconf(_SC_AIO_LISTIO_MAX)) {
        errno = EINVAL;
        return -1;
    }
    struct aiocb *const *l = (struct aiocb *const *)list;
    bool failed = false;
    for (int i = 0; i < n; i++) {
        struct aiocb *cb = l[i];
        if (!cb || cb->aio_lio_opcode == LIO_NOP) {
            continue;
        }
        if (cb->aio_lio_opcode != LIO_READ && cb->aio_lio_opcode != LIO_WRITE) {
            cb->__err = EINVAL;
            cb->__ret = -1;
            failed = true;
            continue;
        }
        if (submit(cb, cb->aio_lio_opcode) < 0) {
            cb->__err = errno;
            cb->__ret = -1;
            failed = true;
        }
    }
    if (mode == LIO_WAIT) {
        while (1) {
            int seen = __atomic_load_n(&done_seq, __ATOMIC_ACQUIRE);
            if (all_done(l, n)) {
                break;
            }
            if (wait_seq(seen, nullptr) == EINTR && !all_done(l, n)) {
                errno = EINTR;
                return -1;
            }
        }
        for (int i = 0; i < n; i++) {
            if (list[i] && list[i]->aio_lio_opcode != LIO_NOP &&
                aio_error(list[i])) {
                failed = true;
            }
        }
    } else if (sev && sev->sigev_notify != SIGEV_NONE) {
        struct lio_waiter *w = malloc(sizeof(*w));
        pthread_attr_t a;
        pthread_t t;
        if (!w) {
            errno = EAGAIN;
            return -1;
        }
        *w = (struct lio_waiter){(struct aiocb **)list, n, *sev};
        pthread_attr_init(&a);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        if (pthread_create(&t, &a, lio_wait_main, w)) {
            free(w);
            errno = EAGAIN;
            return -1;
        }
    }
    if (failed) {
        errno = EIO;
        return -1;
    }
    return 0;
}
