#include <poll.h>
#include <signal.h>
#include <sys/select.h>

#include <pthread_impl.h>
#include <syscall.h>

int poll(struct pollfd fds[], nfds_t nfds, int timeout) {
    return (int)__check_syscall(
        __syscall_cp3(SYS_poll, (long)fds, (long)nfds, timeout));
}

int ppoll(struct pollfd fds[], nfds_t nfds,
          const struct timespec *__restrict timeout,
          const sigset_t *__restrict sigmask) {
    return (int)__check_syscall(__syscall_cp5(SYS_ppoll, (long)fds, (long)nfds,
                                              (long)timeout, (long)sigmask, 8));
}

int select(int nfds, fd_set *__restrict rd, fd_set *__restrict wr,
           fd_set *__restrict ex, struct timeval *__restrict timeout) {
    return (int)__check_syscall(__syscall_cp5(
        SYS_select, nfds, (long)rd, (long)wr, (long)ex, (long)timeout));
}

int pselect(int nfds, fd_set *__restrict rd, fd_set *__restrict wr,
            fd_set *__restrict ex, const struct timespec *__restrict timeout,
            const sigset_t *__restrict sigmask) {
    struct {
        const sigset_t *set;
        long size;
    } sig = {sigmask, 8};
    return (int)__check_syscall(__syscall_cp6(SYS_pselect6, nfds, (long)rd,
                                              (long)wr, (long)ex, (long)timeout,
                                              (long)&sig));
}
