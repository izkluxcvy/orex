#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_sigset_t
#define __NEED_struct_timespec
#include <bits/alltypes.h>

#define POLLIN     0x001
#define POLLPRI    0x002
#define POLLOUT    0x004
#define POLLERR    0x008
#define POLLHUP    0x010
#define POLLNVAL   0x020
#define POLLRDNORM 0x040
#define POLLRDBAND 0x080
#define POLLWRNORM 0x100
#define POLLWRBAND 0x200

typedef unsigned long nfds_t;

struct pollfd {
    int fd;
    short events;
    short revents;
};

int poll(struct pollfd fds[], nfds_t nfds, int timeout);
int ppoll(struct pollfd fds[], nfds_t nfds,
          const struct timespec *__restrict timeout,
          const sigset_t *__restrict sigmask);

#ifdef __cplusplus
}
#endif
