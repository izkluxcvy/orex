#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_time_t
#define __NEED_clockid_t
#define __NEED_struct_timespec
#include <bits/alltypes.h>

#include <fcntl.h>

typedef struct {
    volatile int __value;
    volatile int __waiters;
    int __shared;
    int __pad[5];
} sem_t;

#define SEM_FAILED ((sem_t *)0)

int sem_clockwait(sem_t *__restrict s, clockid_t clock,
                  const struct timespec *__restrict abs);
int sem_close(sem_t *s);
int sem_destroy(sem_t *s);
int sem_getvalue(sem_t *__restrict s, int *__restrict value);
int sem_init(sem_t *s, int pshared, unsigned value);
sem_t *sem_open(const char *name, int flags, ...);
int sem_post(sem_t *s);
int sem_timedwait(sem_t *__restrict s, const struct timespec *__restrict abs);
int sem_trywait(sem_t *s);
int sem_unlink(const char *name);
int sem_wait(sem_t *s);

#ifdef __cplusplus
}
#endif
