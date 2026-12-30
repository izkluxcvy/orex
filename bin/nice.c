#include <err.h>
#include <errno.h>
#include <stdio.h>
#include <unistd.h>

#include "number.h"

int main(int argc, char **argv) {
    // Parse the options
    int incr = 10, c;
    while ((c = getopt(argc, argv, "n:")) != -1) {
        if (c != 'n') {
            fputs("usage: nice [-n increment] utility [argument...]\n", stderr);
            return 125;
        }
        const char *e;
        incr = parse_number(optarg, -1000, 1000,
                            &e); // nice() cuts it to its range
        if (e) {
            errx(125, "%s: bad increment", optarg);
        }
    }
    if (optind >= argc) {
        fputs("usage: nice [-n increment] utility [argument...]\n", stderr);
        return 125;
    }

    // Be nicer, then run it
    errno = 0;
    if (nice(incr) == -1 && errno) {
        warn("nice"); // the utility still runs, as POSIX has it
    }
    execvp(argv[optind], argv + optind);
    int e = errno;
    warn("%s", argv[optind]);
    return e == ENOENT ? 127 : 126;
}
