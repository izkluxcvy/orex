#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include <syscall.h>

unsigned sleep(unsigned seconds) {
    struct timespec req = {seconds, 0}, rem;
    if (nanosleep(&req, &rem) == 0) {
        return 0;
    }
    return (unsigned)rem.tv_sec + (rem.tv_nsec > 0);
}

int getitimer(int which, struct itimerval *cur) {
    return (int)__check_syscall(__syscall2(SYS_getitimer, which, (long)cur));
}

int setitimer(int which, const struct itimerval *__restrict value,
              struct itimerval *__restrict old) {
    return (int)__check_syscall(
        __syscall3(SYS_setitimer, which, (long)value, (long)old));
}

unsigned alarm(unsigned seconds) {
    struct itimerval it = {.it_value = {seconds, 0}}, old = {0};
    setitimer(ITIMER_REAL, &it, &old);
    unsigned left = (unsigned)old.it_value.tv_sec;
    if (old.it_value.tv_usec >= 500000 || (!left && old.it_value.tv_usec)) {
        left++;
    }
    return left;
}
