#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "number.h"

static int signal_of(const char *s) {
    if (!strncasecmp(s, "SIG", 3)) {
        s += 3;
    }

    // In capitals, as str2sig has them
    char up[SIG2STR_MAX];
    size_t i = 0;
    for (; s[i] && i < sizeof(up) - 1; i++) {
        up[i] = s[i] >= 'a' && s[i] <= 'z' ? s[i] - 32 : s[i];
    }
    up[i] = '\0';
    if (!strcmp(up, "0")) {
        return 0;
    }
    int sig;
    return str2sig(up, &sig) == 0 ? sig : -1;
}

static int list(const char *arg) {
    char name[SIG2STR_MAX];

    // -l number: print its name
    if (arg) {
        const char *e;
        int n = parse_number(arg, 1, 255, &e);
        if (e || sig2str(n > 128 ? n - 128 : n, name) != 0) {
            fprintf(stderr, "kill: %s: no such signal\n", arg);
            return 1;
        }
        puts(name);
        return 0;
    }

    // -l: print all the names
    int shown = 0;
    for (int sig = 1; sig < NSIG; sig++) {
        if (sig2str(sig, name) == 0) {
            printf("%s%s", shown ? (shown % 8 ? " " : "\n") : "", name);
            shown++;
        }
    }
    putchar('\n');
    return 0;
}

int main(int argc, char **argv) {
    // Read the signal, or -l
    int sig = SIGTERM, i = 1;
    if (i < argc && !strcmp(argv[i], "-l")) {
        return list(argc > 2 ? argv[2] : NULL);
    }
    if (i < argc && !strcmp(argv[i], "-s") && i + 1 < argc) {
        sig = signal_of(argv[i + 1]);
        i += 2;
    } else if (i < argc && argv[i][0] == '-' && argv[i][1] &&
               strcmp(argv[i], "--")) {
        sig = signal_of(argv[i] + 1);
        i++;
    }
    if (i < argc && !strcmp(argv[i], "--")) {
        i++;
    }
    if (sig < 0 || i >= argc) {
        fputs(sig < 0 ? "kill: no such signal\n"
                      : "usage: kill [-s name | -name | -num] pid...\n",
              stderr);
        return 2;
    }

    // Send it to each
    int status = 0;
    for (; i < argc; i++) {
        const char *e;
        pid_t pid = parse_number(argv[i], INT_MIN + 1, INT_MAX, &e);
        if (e) {
            fprintf(stderr, "kill: %s: not a pid\n", argv[i]);
            status = 1;
        } else if (kill(pid, sig) != 0) {
            fprintf(stderr, "kill: %s: %s\n", argv[i], strerror(errno));
            status = 1;
        }
    }
    return status;
}
