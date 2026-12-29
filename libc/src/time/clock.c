#include <errno.h>
#include <signal.h>
#include <sys/time.h>
#include <time.h>

#include <pthread_impl.h>
#include <syscall.h>

int clock_gettime(clockid_t clock, struct timespec *ts) {
    return (int)__check_syscall(__syscall2(SYS_clock_gettime, clock, (long)ts));
}

int clock_settime(clockid_t clock, const struct timespec *ts) {
    return (int)__check_syscall(__syscall2(SYS_clock_settime, clock, (long)ts));
}

int clock_getres(clockid_t clock, struct timespec *res) {
    return (int)__check_syscall(__syscall2(SYS_clock_getres, clock, (long)res));
}

int clock_nanosleep(clockid_t clock, int flags, const struct timespec *req,
                    struct timespec *rem) {
    return (int)-__syscall_cp4(SYS_clock_nanosleep, clock, flags, (long)req,
                               (long)rem);
}

int nanosleep(const struct timespec *req, struct timespec *rem) {
    return (int)__check_syscall(
        __syscall_cp2(SYS_nanosleep, (long)req, (long)rem));
}

time_t time(time_t *t) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if (t) {
        *t = ts.tv_sec;
    }
    return ts.tv_sec;
}

int gettimeofday(struct timeval *__restrict tv, void *__restrict tz) {
    (void)tz;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    if (tv) {
        tv->tv_sec = ts.tv_sec;
        tv->tv_usec = ts.tv_nsec / 1000;
    }
    return 0;
}

clock_t clock() {
    struct timespec ts;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0) {
        return (clock_t)-1;
    }
    return ts.tv_sec * CLOCKS_PER_SEC +
           ts.tv_nsec / (1'000'000'000 / CLOCKS_PER_SEC);
}

int clock_getcpuclockid(pid_t pid, clockid_t *clock) {
    if (pid && kill(pid, 0) != 0 && errno == ESRCH) {
        return ESRCH;
    }
    *clock =
        pid ? (clockid_t)((~(unsigned)pid << 3) | 2) : CLOCK_PROCESS_CPUTIME_ID;
    return 0;
}

int timespec_get(struct timespec *ts, int base) {
    return base == TIME_UTC && clock_gettime(CLOCK_REALTIME, ts) == 0 ? base
                                                                      : 0;
}

int timespec_getres(struct timespec *ts, int base) {
    return base == TIME_UTC && clock_getres(CLOCK_REALTIME, ts) == 0 ? base : 0;
}

double difftime(time_t a, time_t b) { return (double)a - (double)b; }
