#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile int xcpu;

static void on_xcpu(int sig) {
    (void)sig;
    xcpu = 1;
}

static void child(int which) {
    struct rlimit r;
    if (which == RLIMIT_NOFILE) {
        r = (struct rlimit){8, 8};
        setrlimit(RLIMIT_NOFILE, &r);
        int n = 0;
        while (open("/", O_RDONLY) >= 0) {
            n++;
        }
        printf("NOFILE 8: %d more opened, then %s\n", n, strerror(errno));
    } else if (which == RLIMIT_FSIZE) {
        signal(SIGXFSZ, SIG_IGN);
        r = (struct rlimit){1000, 1000};
        setrlimit(RLIMIT_FSIZE, &r);
        int fd = open("/tmp.lim", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        char buf[600] = {0};
        ssize_t a = write(fd, buf, sizeof(buf));
        ssize_t b = write(fd, buf, sizeof(buf));
        ssize_t c = write(fd, buf, sizeof(buf));
        printf("FSIZE 1000: writes of 600: %zd, %zd, %zd (%s)\n", a, b, c,
               strerror(errno));
        unlink("/tmp.lim");
    } else if (which == RLIMIT_AS) {
        r = (struct rlimit){64 << 20, 64 << 20};
        setrlimit(RLIMIT_AS, &r);
        void *(*volatile alloc)(size_t) = malloc;
        void *small = alloc(1 << 20);
        void *big = alloc(128 << 20);
        printf("AS 64 MiB: 1 MiB %s, 128 MiB %s\n", small ? "ok" : "fail",
               big ? "ok" : "fail");
    } else if (which == RLIMIT_CPU) {
        signal(SIGXCPU, on_xcpu);
        r = (struct rlimit){1, 2};
        setrlimit(RLIMIT_CPU, &r);
        while (!xcpu) {
        }
        struct tms t;
        times(&t);
        printf("CPU 1s: %ld ticks of user\n", (long)t.tms_utime);
        while (1) {
        }
    }
    exit(0);
}

int main() {
    int limits[] = {RLIMIT_NOFILE, RLIMIT_FSIZE, RLIMIT_AS, RLIMIT_CPU};
    for (int i = 0; i < 4; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            child(limits[i]);
        }
        int st;
        waitpid(pid, &st, 0);
        if (WIFSIGNALED(st)) {
            printf("  killed by signal %d\n", WTERMSIG(st));
        }
    }
    struct rusage ru;
    getrusage(RUSAGE_CHILDREN, &ru);
    printf("the children used %ld.%02ld s of CPU\n", (long)ru.ru_utime.tv_sec,
           (long)ru.ru_utime.tv_usec / 10000);
    return 0;
}
