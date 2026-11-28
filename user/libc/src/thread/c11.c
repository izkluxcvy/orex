#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <threads.h>

static int result(int e) {
    switch (e) {
    case 0:
        return thrd_success;
    case EBUSY:
        return thrd_busy;
    case ETIMEDOUT:
        return thrd_timedout;
    case ENOMEM:
    case EAGAIN:
        return thrd_nomem;
    default:
        return thrd_error;
    }
}

struct start {
    thrd_start_t func;
    void *arg;
};

static void *trampoline(void *p) {
    struct start s = *(struct start *)p;
    free(p);
    return (void *)(intptr_t)s.func(s.arg);
}

int thrd_create(thrd_t *thr, thrd_start_t func, void *arg) {
    struct start *s = malloc(sizeof(*s));
    if (!s) {
        return thrd_nomem;
    }
    *s = (struct start){func, arg};
    int e = pthread_create(thr, nullptr, trampoline, s);
    if (e) {
        free(s);
    }
    return result(e);
}

thrd_t thrd_current() { return pthread_self(); }
int thrd_detach(thrd_t thr) { return result(pthread_detach(thr)); }
int thrd_equal(thrd_t a, thrd_t b) { return pthread_equal(a, b); }
void thrd_exit(int res) { pthread_exit((void *)(intptr_t)res); }
void thrd_yield() { sched_yield(); }

int thrd_join(thrd_t thr, int *res) {
    void *v;
    int e = pthread_join(thr, &v);
    if (!e && res) {
        *res = (int)(intptr_t)v;
    }
    return result(e);
}

int thrd_sleep(const struct timespec *duration, struct timespec *remaining) {
    if (!nanosleep(duration, remaining)) {
        return 0;
    }
    return errno == EINTR ? -1 : -2;
}

int mtx_init(mtx_t *mtx, int type) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, type & mtx_recursive ? PTHREAD_MUTEX_RECURSIVE
                                                       : PTHREAD_MUTEX_NORMAL);
    int e = pthread_mutex_init(mtx, &a);
    pthread_mutexattr_destroy(&a);
    return result(e);
}

void mtx_destroy(mtx_t *mtx) { pthread_mutex_destroy(mtx); }
int mtx_lock(mtx_t *mtx) { return result(pthread_mutex_lock(mtx)); }
int mtx_trylock(mtx_t *mtx) { return result(pthread_mutex_trylock(mtx)); }
int mtx_unlock(mtx_t *mtx) { return result(pthread_mutex_unlock(mtx)); }

int mtx_timedlock(mtx_t *__restrict mtx, const struct timespec *__restrict ts) {
    return result(pthread_mutex_timedlock(mtx, ts));
}

int cnd_init(cnd_t *cond) { return result(pthread_cond_init(cond, NULL)); }
void cnd_destroy(cnd_t *cond) { pthread_cond_destroy(cond); }
int cnd_signal(cnd_t *cond) { return result(pthread_cond_signal(cond)); }
int cnd_broadcast(cnd_t *cond) { return result(pthread_cond_broadcast(cond)); }
int cnd_wait(cnd_t *cond, mtx_t *mtx) {
    return result(pthread_cond_wait(cond, mtx));
}

int cnd_timedwait(cnd_t *__restrict cond, mtx_t *__restrict mtx,
                  const struct timespec *__restrict ts) {
    return result(pthread_cond_timedwait(cond, mtx, ts));
}

int tss_create(tss_t *key, tss_dtor_t dtor) {
    return result(pthread_key_create(key, dtor));
}
void tss_delete(tss_t key) { pthread_key_delete(key); }
void *tss_get(tss_t key) { return pthread_getspecific(key); }
int tss_set(tss_t key, void *val) {
    return result(pthread_setspecific(key, val));
}

void call_once(once_flag *flag, void (*func)(void)) {
    pthread_once(flag, func);
}
