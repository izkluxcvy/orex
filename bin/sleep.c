#include <err.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int main(int argc, char **argv) {
    int i = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1;
    if (argc - i != 1) {
        fputs("usage: sleep time\n", stderr);
        return 1;
    }
    char *e;
    double t = strtod(argv[i], &e);
    if (e == argv[i] || *e || !(t >= 0)) {
        errx(1, "%s: bad time", argv[i]);
    }
    if (t > 1e15) {
        t = 1e15; // what a time_t holds; inf comes here too
    }
    struct timespec ts = {(time_t)t, (long)((t - (double)(time_t)t) * 1e9)};
    while (nanosleep(&ts, &ts) && errno == EINTR) {
    }
    return 0;
}
