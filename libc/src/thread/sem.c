#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <libc.h>
#include <pthread_impl.h>

int sem_init(sem_t *s, int pshared, unsigned value) {
    if (value > SEM_VALUE_MAX) {
        errno = EINVAL;
        return -1;
    }
    *s = (sem_t){.__value = (int)value, .__shared = pshared != 0};
    return 0;
}

int sem_destroy(sem_t *s) {
    (void)s;
    return 0;
}

int sem_getvalue(sem_t *__restrict s, int *__restrict value) {
    *value = s->__value;
    return 0;
}

int sem_post(sem_t *s) {
    int v;
    do {
        v = s->__value;
        if (v == SEM_VALUE_MAX) {
            errno = EOVERFLOW;
            return -1;
        }
    } while (__sync_val_compare_and_swap(&s->__value, v, v + 1) != v);
    if (s->__waiters) {
        __wake_p(&s->__value, 1, s->__shared);
    }
    return 0;
}

int sem_trywait(sem_t *s) {
    int v;
    while ((v = s->__value) > 0) {
        if (__sync_val_compare_and_swap(&s->__value, v, v - 1) == v) {
            return 0;
        }
    }
    errno = EAGAIN;
    return -1;
}

int sem_clockwait(sem_t *__restrict s, clockid_t clock,
                  const struct timespec *__restrict abs) {
    pthread_testcancel();
    while (1) {
        if (sem_trywait(s) == 0) {
            return 0;
        }
        __atomic_fetch_add(&s->__waiters, 1, __ATOMIC_SEQ_CST);
        int e = __timedwait_p(&s->__value, 0, clock, abs, 1, s->__shared);
        __atomic_fetch_sub(&s->__waiters, 1, __ATOMIC_SEQ_CST);
        if (e == ETIMEDOUT || e == EINVAL || e == EINTR) {
            errno = e;
            return -1;
        }
    }
}

int sem_timedwait(sem_t *__restrict s, const struct timespec *__restrict abs) {
    return sem_clockwait(s, CLOCK_REALTIME, abs);
}

int sem_wait(sem_t *s) { return sem_clockwait(s, CLOCK_REALTIME, nullptr); }

/*
 * named semaphores
 */

#define SEM_DIR  "/dev/shm/sem."
#define SEM_OPEN 64

static struct {
    dev_t dev;
    ino_t ino;
    sem_t *sem;
    int refs;
} opened[SEM_OPEN];
static volatile int open_lock;

static int sem_path(const char *name, char *out) {
    while (*name == '/') {
        name++;
    }
    size_t n = strlen(name);
    if (!n || strchr(name, '/')) {
        errno = EINVAL;
        return -1;
    }
    if (n > NAME_MAX - (sizeof(SEM_DIR) - 1 - 9)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(out, SEM_DIR, sizeof(SEM_DIR) - 1);
    memcpy(out + sizeof(SEM_DIR) - 1, name, n + 1);
    return 0;
}

static sem_t *map_sem(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) {
        return SEM_FAILED;
    }
    if (st.st_size < (off_t)sizeof(sem_t)) {
        errno = EINVAL;
        return SEM_FAILED;
    }
    __lock(&open_lock);
    int slot = -1;
    for (int i = 0; i < SEM_OPEN; i++) {
        if (opened[i].refs && opened[i].dev == st.st_dev &&
            opened[i].ino == st.st_ino) {
            opened[i].refs++;
            __unlock(&open_lock);
            return opened[i].sem;
        }
        if (!opened[i].refs && slot < 0) {
            slot = i;
        }
    }
    if (slot < 0) {
        __unlock(&open_lock);
        errno = EMFILE;
        return SEM_FAILED;
    }
    sem_t *s =
        mmap(nullptr, sizeof(sem_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (s == MAP_FAILED) {
        __unlock(&open_lock);
        return SEM_FAILED;
    }
    opened[slot].dev = st.st_dev;
    opened[slot].ino = st.st_ino;
    opened[slot].sem = s;
    __unlock(&open_lock);
    return s;
}

static int create(const char *path, mode_t mode, unsigned value) {
    char tmp[64];
    for (int tries = 0; tries < 100; tries++) {
        snprintf(tmp, sizeof(tmp), SEM_DIR "tmp.%08lx",
                 (unsigned long)__random_u64() & 0xffff'ffffUL);
        int fd = open(tmp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, mode);
        if (fd < 0) {
            if (errno == EEXIST) {
                continue;
            }
            return -1;
        }
        sem_t s = (sem_t){.__value = (int)value, .__shared = 1};
        int ok = write(fd, &s, sizeof(s)) == (ssize_t)sizeof(s);
        int r = ok ? link(tmp, path) : -1;
        int e = errno;
        unlink(tmp);
        if (r != 0) {
            close(fd);
            errno = ok ? e : EIO;
            return -1;
        }
        return fd;
    }
    errno = EEXIST;
    return -1;
}

sem_t *sem_open(const char *name, int flags, ...) {
    char path[sizeof(SEM_DIR) + NAME_MAX];
    if (sem_path(name, path) != 0) {
        return SEM_FAILED;
    }
    if (flags & ~(O_CREAT | O_EXCL)) {
        errno = EINVAL;
        return SEM_FAILED;
    }
    int fd = -1;
    if (flags & O_CREAT) {
        va_list ap;
        va_start(ap, flags);
        mode_t mode = va_arg(ap, mode_t);
        unsigned value = va_arg(ap, unsigned);
        va_end(ap);
        if (value > SEM_VALUE_MAX) {
            errno = EINVAL;
            return SEM_FAILED;
        }
        fd = create(path, mode, value);
        if (fd < 0 && (errno != EEXIST || (flags & O_EXCL))) {
            return SEM_FAILED;
        }
    }
    if (fd < 0 && (fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW)) < 0) {
        return SEM_FAILED;
    }
    int saved = errno;
    sem_t *s = map_sem(fd);
    int e = errno;
    close(fd);
    errno = s == SEM_FAILED ? e : saved;
    return s;
}

int sem_close(sem_t *s) {
    __lock(&open_lock);
    for (int i = 0; i < SEM_OPEN; i++) {
        if (opened[i].refs && opened[i].sem == s) {
            if (--opened[i].refs == 0) {
                munmap(s, sizeof(sem_t));
            }
            __unlock(&open_lock);
            return 0;
        }
    }
    __unlock(&open_lock);
    errno = EINVAL;
    return -1;
}

int sem_unlink(const char *name) {
    char path[sizeof(SEM_DIR) + NAME_MAX];
    return sem_path(name, path) ? -1 : unlink(path);
}
