#include <err.h>
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <sys/resource.h>
#include <unistd.h>

#include "number.h"

int main(int argc, char **argv) {
    // Parse the options
    int which = PRIO_PROCESS, c, have = 0, incr = 0;
    while ((c = getopt(argc, argv, "gpun:")) != -1) {
        switch (c) {
        case 'g':
            which = PRIO_PGRP;
            break;
        case 'p':
            which = PRIO_PROCESS;
            break;
        case 'u':
            which = PRIO_USER;
            break;
        case 'n': {
            const char *e;
            incr = parse_number(optarg, -1000, 1000, &e);
            if (e) {
                errx(1, "%s: bad increment", optarg);
            }
            have = 1;
            break;
        }
        default:
            goto usage;
        }
    }
    if (!have || optind == argc) {
    usage:
        fputs("usage: renice [-g|-p|-u] -n increment ID...\n", stderr);
        return 1;
    }

    // Change each operand
    int status = 0;
    for (int i = optind; i < argc; i++) {
        // The ID, or a user's name
        const char *e;
        id_t id = parse_number(argv[i], 0, INT_MAX, &e);
        if (e && which == PRIO_USER) {
            struct passwd *pw = getpwnam(argv[i]);
            if (!pw) {
                warnx("%s: no such user", argv[i]);
                status = 1;
                continue;
            }
            id = pw->pw_uid, e = NULL;
        }
        if (e) {
            warnx("%s: bad ID", argv[i]);
            status = 1;
            continue;
        }

        // From what it is now to what it is to be
        errno = 0;
        int old = getpriority(which, id);
        if (old == -1 && errno) {
            warn("%s", argv[i]);
            status = 1;
            continue;
        }
        if (setpriority(which, id, old + incr)) {
            warn("%s", argv[i]);
            status = 1;
        }
    }
    return status;
}
