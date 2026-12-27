#pragma once

#include_next <sys/time.h>

#include <time.h>

#define timespecclear(ts) ((ts)->tv_sec = (ts)->tv_nsec = 0)
#define timespecisset(ts) ((ts)->tv_sec || (ts)->tv_nsec)
#define timespeccmp(a, b, op)                                                  \
    ((a)->tv_sec == (b)->tv_sec ? (a)->tv_nsec op(b)->tv_nsec                  \
                                : (a)->tv_sec op(b)->tv_sec)
#define timespecadd(a, b, r)                                                   \
    do {                                                                       \
        (r)->tv_sec = (a)->tv_sec + (b)->tv_sec;                               \
        (r)->tv_nsec = (a)->tv_nsec + (b)->tv_nsec;                            \
        if ((r)->tv_nsec >= 1000000000L) {                                     \
            (r)->tv_sec++, (r)->tv_nsec -= 1000000000L;                        \
        }                                                                      \
    } while (0)
#define timespecsub(a, b, r)                                                   \
    do {                                                                       \
        (r)->tv_sec = (a)->tv_sec - (b)->tv_sec;                               \
        (r)->tv_nsec = (a)->tv_nsec - (b)->tv_nsec;                            \
        if ((r)->tv_nsec < 0) {                                                \
            (r)->tv_sec--, (r)->tv_nsec += 1000000000L;                        \
        }                                                                      \
    } while (0)
#ifndef timerisset
#define timerclear(tv) ((tv)->tv_sec = (tv)->tv_usec = 0)
#define timerisset(tv) ((tv)->tv_sec || (tv)->tv_usec)
#define timercmp(a, b, op)                                                     \
    ((a)->tv_sec == (b)->tv_sec ? (a)->tv_usec op(b)->tv_usec                  \
                                : (a)->tv_sec op(b)->tv_sec)
#define timeradd(a, b, r)                                                      \
    do {                                                                       \
        (r)->tv_sec = (a)->tv_sec + (b)->tv_sec;                               \
        (r)->tv_usec = (a)->tv_usec + (b)->tv_usec;                            \
        if ((r)->tv_usec >= 1000000) {                                         \
            (r)->tv_sec++, (r)->tv_usec -= 1000000;                            \
        }                                                                      \
    } while (0)
#define timersub(a, b, r)                                                      \
    do {                                                                       \
        (r)->tv_sec = (a)->tv_sec - (b)->tv_sec;                               \
        (r)->tv_usec = (a)->tv_usec - (b)->tv_usec;                            \
        if ((r)->tv_usec < 0) {                                                \
            (r)->tv_sec--, (r)->tv_usec += 1000000;                            \
        }                                                                      \
    } while (0)
#endif
#define TIMEVAL_TO_TIMESPEC(tv, ts)                                            \
    ((ts)->tv_sec = (tv)->tv_sec, (ts)->tv_nsec = (tv)->tv_usec * 1000)
#define TIMESPEC_TO_TIMEVAL(tv, ts)                                            \
    ((tv)->tv_sec = (ts)->tv_sec, (tv)->tv_usec = (ts)->tv_nsec / 1000)
