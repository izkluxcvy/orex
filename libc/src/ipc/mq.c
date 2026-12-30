#include <errno.h>
#include <mqueue.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdlib.h>
#include <unistd.h>

#include "pthread_impl.h"
#include "syscall.h"

#define SIGEV_THREAD_ID 4

static void cancel_helper(mqd_t queue);

static const char *skip_slash(const char *name) {
    if (name[0] != '/') {
        errno = EINVAL;
        return nullptr;
    }
    return name + 1;
}

mqd_t mq_open(const char *name, int flags, ...) {
    mode_t mode = 0;
    struct mq_attr *attr = nullptr;
    if (flags & O_CREAT) {
        va_list args;
        va_start(args, flags);
        mode = va_arg(args, mode_t);
        attr = va_arg(args, struct mq_attr *);
        va_end(args);
    }
    const char *kernel_name = skip_slash(name);
    if (!kernel_name) {
        return -1;
    }
    return __check_syscall(
        __syscall4(SYS_mq_open, (long)kernel_name, flags, mode, (long)attr));
}

int mq_close(mqd_t queue) {
    cancel_helper(queue);
    return close(queue);
}

int mq_unlink(const char *name) {
    const char *kernel_name = skip_slash(name);
    if (!kernel_name) {
        return -1;
    }
    return __check_syscall(__syscall1(SYS_mq_unlink, (long)kernel_name));
}

int mq_timedsend(mqd_t queue, const char *data, size_t len, unsigned priority,
                 const struct timespec *deadline) {
    return __check_syscall(__syscall_cp5(SYS_mq_timedsend, queue, (long)data,
                                         len, priority, (long)deadline));
}

int mq_send(mqd_t queue, const char *data, size_t len, unsigned priority) {
    return mq_timedsend(queue, data, len, priority, nullptr);
}

ssize_t mq_timedreceive(mqd_t queue, char *__restrict data, size_t size,
                        unsigned *__restrict priority,
                        const struct timespec *__restrict deadline) {
    return __check_syscall(__syscall_cp5(SYS_mq_timedreceive, queue, (long)data,
                                         size, (long)priority, (long)deadline));
}

ssize_t mq_receive(mqd_t queue, char *data, size_t size, unsigned *priority) {
    return mq_timedreceive(queue, data, size, priority, nullptr);
}

int mq_getattr(mqd_t queue, struct mq_attr *attr) {
    return __check_syscall(__syscall3(SYS_mq_getsetattr, queue, 0, (long)attr));
}

int mq_setattr(mqd_t queue, const struct mq_attr *__restrict attr,
               struct mq_attr *__restrict old) {
    return __check_syscall(
        __syscall3(SYS_mq_getsetattr, queue, (long)attr, (long)old));
}

struct helper {
    void (*function)(union sigval value);
    union sigval value;
    mqd_t queue;
    int thread_id;
    volatile bool is_cancelled;
    sem_t is_started;
    sem_t is_ready;
    struct helper *next;
};

static struct helper *helpers;
static volatile int lock;

static void add_to_list(struct helper *helper) {
    __lock(&lock);
    helper->next = helpers;
    helpers = helper;
    __unlock(&lock);
}

static void remove_from_list(struct helper *helper) {
    __lock(&lock);
    for (struct helper **link = &helpers; *link; link = &(*link)->next) {
        if (*link == helper) {
            *link = helper->next;
            break;
        }
    }
    __unlock(&lock);
}

static void wake_helper(const struct helper *helper) {
    __syscall3(SYS_tgkill, getpid(), helper->thread_id, SIGTIMER);
}

static void cancel_helper(mqd_t queue) {
    __lock(&lock);
    for (struct helper *helper = helpers; helper; helper = helper->next) {
        if (helper->queue == queue) {
            helper->is_cancelled = true;
            wake_helper(helper);
        }
    }
    __unlock(&lock);
}

static void *run_helper(void *arg) {

    struct helper *helper = arg;
    helper->thread_id = __pthread_self()->tid;
    sem_post(&helper->is_started);
    sem_wait(&helper->is_ready);

    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGTIMER);
    while (!helper->is_cancelled &&
           sigwaitinfo(&signals, nullptr) != SIGTIMER) {
    }

    remove_from_list(helper);
    if (!helper->is_cancelled) {
        helper->function(helper->value);
    }
    sem_destroy(&helper->is_started);
    sem_destroy(&helper->is_ready);
    free(helper);
    return nullptr;
}

static int start_helper(struct helper *helper,
                        const pthread_attr_t *wanted_attributes) {
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    if (wanted_attributes) {
        attributes = *wanted_attributes;
    }
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);

    pthread_t thread;
    sigset_t old_mask;
    __block_signals(&old_mask);
    int error = pthread_create(&thread, &attributes, run_helper, helper);
    __restore_signals(&old_mask);
    return error;
}

static int register_helper(mqd_t queue, const struct sigevent *event) {

    struct helper *helper = calloc(1, sizeof *helper);
    if (!helper) {
        errno = ENOMEM;
        return -1;
    }
    helper->function = event->sigev_notify_function;
    helper->value = event->sigev_value;
    helper->queue = queue;
    sem_init(&helper->is_started, 0, 0);
    sem_init(&helper->is_ready, 0, 0);
    if (start_helper(helper, event->sigev_notify_attributes) != 0) {
        free(helper);
        errno = EAGAIN;
        return -1;
    }
    while (sem_wait(&helper->is_started) != 0) {
    }

    struct sigevent to_thread = {
        .sigev_signo = SIGTIMER,
        .sigev_notify = SIGEV_THREAD_ID,
        .sigev_value = event->sigev_value,
    };
    to_thread.__sev.__pad[0] = helper->thread_id;
    long result = __syscall2(SYS_mq_notify, queue, (long)&to_thread);

    if (result == 0) {
        add_to_list(helper);
    } else {
        helper->is_cancelled = true;
    }
    sem_post(&helper->is_ready);
    return __check_syscall(result);
}

int mq_notify(mqd_t queue, const struct sigevent *event) {
    if (event && event->sigev_notify == SIGEV_THREAD) {
        return register_helper(queue, event);
    }
    long result = __syscall2(SYS_mq_notify, queue, (long)event);
    if (result == 0 && !event) {
        cancel_helper(queue);
    }
    return __check_syscall(result);
}
