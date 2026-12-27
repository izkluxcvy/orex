#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_time_t
#define __NEED_suseconds_t
#include <bits/alltypes.h>

struct timeval {
    time_t tv_sec;
    suseconds_t tv_usec;
};

struct itimerval {
    struct timeval it_interval, it_value;
};

#define ITIMER_REAL    0
#define ITIMER_VIRTUAL 1
#define ITIMER_PROF    2

int getitimer(int which, struct itimerval *cur);
#define timerisset(t) ((t)->tv_sec || (t)->tv_usec)
#define timerclear(t) ((t)->tv_sec = (t)->tv_usec = 0)
#define timercmp(a, b, op)                                                     \
    ((a)->tv_sec == (b)->tv_sec ? (a)->tv_usec op(b)->tv_usec                  \
                                : (a)->tv_sec op(b)->tv_sec)
#define timeradd(a, b, r)                                                      \
    do {                                                                       \
        (r)->tv_sec = (a)->tv_sec + (b)->tv_sec;                               \
        (r)->tv_usec = (a)->tv_usec + (b)->tv_usec;                            \
        if ((r)->tv_usec >= 1000000) {                                         \
            (r)->tv_sec++;                                                     \
            (r)->tv_usec -= 1000000;                                           \
        }                                                                      \
    } while (0)
#define timersub(a, b, r)                                                      \
    do {                                                                       \
        (r)->tv_sec = (a)->tv_sec - (b)->tv_sec;                               \
        (r)->tv_usec = (a)->tv_usec - (b)->tv_usec;                            \
        if ((r)->tv_usec < 0) {                                                \
            (r)->tv_sec--;                                                     \
            (r)->tv_usec += 1000000;                                           \
        }                                                                      \
    } while (0)

int gettimeofday(struct timeval *__restrict tv, void *__restrict tz);
int setitimer(int which, const struct itimerval *__restrict value,
              struct itimerval *__restrict old);
int utimes(const char *path, const struct timeval times[2]);

#include <sys/select.h>

#ifdef __cplusplus
}
#endif
