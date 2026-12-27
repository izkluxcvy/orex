#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <pthread_impl.h>
#include <syscall.h>

#define SIGEV_THREAD_ID 4

struct helper {
    void (*fn)(union sigval);
    union sigval value;
    int kid; // kernel's timer id
    volatile int gone;
    sem_t ready, go;
    int tid;
};

static int is_helper(timer_t t) { return (uintptr_t)t >= 4096; }

#define ID(t) (is_helper(t) ? ((struct helper *)(t))->kid : (long)(t))

static void *helper_main(void *arg) {
    struct helper *h = arg;
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTIMER);
    h->tid = __pthread_self()->tid;
    sem_post(&h->ready);
    sem_wait(&h->go);
    while (!h->gone) {
        siginfo_t si;
        if (sigwaitinfo(&set, &si) == SIGTIMER && !h->gone) {
            h->fn(h->value);
        }
    }
    sem_destroy(&h->ready);
    sem_destroy(&h->go);
    free(h);
    return nullptr;
}

static int thread_timer(clockid_t clock, struct sigevent *sev, timer_t *id) {
    struct helper *h = calloc(1, sizeof(*h));
    if (!h) {
        errno = EAGAIN;
        return -1;
    }
    h->fn = sev->sigev_notify_function;
    h->value = sev->sigev_value;
    sem_init(&h->ready, 0, 0);
    sem_init(&h->go, 0, 0);

    pthread_attr_t a;
    if (sev->sigev_notify_attributes) {
        a = *sev->sigev_notify_attributes;
    } else {
        pthread_attr_init(&a);
    }
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    sigset_t all, old;
    sigfillset(&all);
    __syscall4(SYS_rt_sigprocmask, SIG_BLOCK, (long)&all, (long)&old, 8);
    pthread_t t;
    int e = pthread_create(&t, &a, helper_main, h);
    __syscall4(SYS_rt_sigprocmask, SIG_SETMASK, (long)&old, 0, 8);
    if (e) {
        free(h);
        errno = EAGAIN;
        return -1;
    }
    sem_wait(&h->ready);

    struct sigevent k = {.sigev_signo = SIGTIMER,
                         .sigev_notify = SIGEV_THREAD_ID};
    k.sigev_value.sival_ptr = h;
    k.__sev.__pad[0] = h->tid;
    long r = __syscall3(SYS_timer_create, clock, (long)&k, (long)&h->kid);
    if (r) {
        h->gone = 1;
    }
    sem_post(&h->go);
    if (r) {
        return (int)__syscall_ret(r);
    }
    *id = (timer_t)h;
    return 0;
}

int timer_create(clockid_t clock, struct sigevent *__restrict sev,
                 timer_t *__restrict id) {
    if (sev && sev->sigev_notify == SIGEV_THREAD) {
        return thread_timer(clock, sev, id);
    }
    int kid;
    long r = __syscall3(SYS_timer_create, clock, (long)sev, (long)&kid);
    if (r) {
        return (int)__syscall_ret(r);
    }
    *id = (timer_t)(long)kid;
    return 0;
}

int timer_delete(timer_t id) {
    long r = __syscall1(SYS_timer_delete, ID(id));
    if (!r && is_helper(id)) {
        struct helper *h = (struct helper *)id;
        h->gone = 1;
        __syscall3(SYS_tgkill, getpid(), h->tid, SIGTIMER);
    }
    return (int)__syscall_ret(r);
}

int timer_getoverrun(timer_t id) {
    return (int)__syscall_ret(__syscall1(SYS_timer_getoverrun, ID(id)));
}

int timer_gettime(timer_t id, struct itimerspec *cur) {
    return (int)__syscall_ret(__syscall2(SYS_timer_gettime, ID(id), (long)cur));
}

int timer_settime(timer_t id, int flags,
                  const struct itimerspec *__restrict value,
                  struct itimerspec *__restrict old) {
    return (int)__syscall_ret(
        __syscall4(SYS_timer_settime, ID(id), flags, (long)value, (long)old));
}
