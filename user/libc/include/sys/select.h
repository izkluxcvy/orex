#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_time_t
#define __NEED_suseconds_t
#define __NEED_sigset_t
#define __NEED_struct_timespec
#include <bits/alltypes.h>

#include <sys/time.h>

#define FD_SETSIZE 1024

typedef struct {
    unsigned long fds_bits[FD_SETSIZE / (8 * sizeof(unsigned long))];
} fd_set;

#define __FD_WORD(fd) ((fd) / (8 * sizeof(unsigned long)))
#define __FD_BIT(fd)  (1UL << ((fd) % (8 * sizeof(unsigned long))))

#define FD_ZERO(set)                                                           \
    do {                                                                       \
        for (unsigned __i = 0; __i < FD_SETSIZE / (8 * sizeof(unsigned long)); \
             __i++) {                                                          \
            (set)->fds_bits[__i] = 0;                                          \
        }                                                                      \
    } while (0)
#define FD_SET(fd, set)   ((set)->fds_bits[__FD_WORD(fd)] |= __FD_BIT(fd))
#define FD_CLR(fd, set)   ((set)->fds_bits[__FD_WORD(fd)] &= ~__FD_BIT(fd))
#define FD_ISSET(fd, set) (((set)->fds_bits[__FD_WORD(fd)] & __FD_BIT(fd)) != 0)

int pselect(int nfds, fd_set *__restrict rd, fd_set *__restrict wr,
            fd_set *__restrict ex, const struct timespec *__restrict timeout,
            const sigset_t *__restrict sigmask);
int select(int nfds, fd_set *__restrict rd, fd_set *__restrict wr,
           fd_set *__restrict ex, struct timeval *__restrict timeout);

#ifdef __cplusplus
}
#endif
