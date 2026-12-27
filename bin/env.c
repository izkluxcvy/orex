#include <err.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    // Parse the options, then name=value
    int i = 1;
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "-i") || !strcmp(argv[i], "-")) {
            static char *none[] = {NULL};
            environ = none;
        } else if (!strcmp(argv[i], "--")) {
            i++;
            break;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            fputs("usage: env [-i] [name=value]... [utility [argument...]]\n",
                  stderr);
            return 125;
        } else {
            break;
        }
    }
    for (; i < argc && strchr(argv[i], '='); i++) {
        if (putenv(argv[i])) {
            err(125, "%s", argv[i]);
        }
    }

    // No command: print the environment; else run it
    if (i == argc) {
        for (char **e = environ; *e; e++) {
            puts(*e);
        }
        return fflush(stdout) ? 1 : 0;
    }
    execvp(argv[i], argv + i);
    int e = errno;
    warn("%s", argv[i]);
    return e == ENOENT ? 127 : 126;
}
