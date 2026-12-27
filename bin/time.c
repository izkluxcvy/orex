#include <err.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv) {
    // Parse the options
    int c;
    while ((c = getopt(argc, argv, "p")) != -1) {
        if (c != 'p') {
            fputs("usage: time [-p] utility [argument...]\n", stderr);
            return 1;
        }
    }
    if (optind == argc) {
        fputs("usage: time [-p] utility [argument...]\n", stderr);
        return 1;
    }

    // Run it
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pid_t pid = fork();
    if (pid < 0) {
        err(1, "fork");
    }
    if (pid == 0) {
        execvp(argv[optind], argv + optind);
        int e = errno;
        warn("%s", argv[optind]);
        _exit(e == ENOENT ? 127 : 126);
    }
    signal(SIGINT, SIG_IGN), signal(SIGQUIT, SIG_IGN); // the utility's to take

    // Wait; the times
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    clock_gettime(CLOCK_MONOTONIC, &t1);
    struct tms tm;
    times(&tm);
    double hz = (double)sysconf(_SC_CLK_TCK);
    double real = (double)(t1.tv_sec - t0.tv_sec) +
                  (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    fprintf(stderr, "real %.2f\nuser %.2f\nsys %.2f\n", real,
            (double)tm.tms_cutime / hz, (double)tm.tms_cstime / hz);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}
