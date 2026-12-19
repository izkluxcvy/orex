#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <time.h>
#include <unistd.h>

static const char *name;

static int usage() {
    if (!strcmp(name, "shutdown")) {
        fprintf(stderr,
                "usage: shutdown -h|-p|-r [now|+minutes|hh:mm] [message]\n");
    } else {
        fprintf(stderr, "usage: %s [-f]\n", name);
    }
    return 2;
}

static long delay_of(const char *when) {
    // now
    if (!strcmp(when, "now")) {
        return 0;
    }

    // +minutes
    char *end;
    if (when[0] == '+') {
        long m = strtol(when + 1, &end, 10);
        return *end || m < 0 ? -1 : m * 60;
    }

    // hh:mm
    long h = strtol(when, &end, 10);
    if (*end != ':') {
        return -1;
    }
    long m = strtol(end + 1, &end, 10);
    if (*end || h < 0 || h > 23 || m < 0 || m > 59) {
        return -1;
    }
    time_t t = time(nullptr);
    struct tm *tm = localtime(&t);
    long d = (h * 60 + m) * 60 - ((long)tm->tm_hour * 60 + tm->tm_min) * 60 -
             tm->tm_sec;
    return d < 0 ? d + 24 * 3600 : d;
}

int main(int argc, char *argv[]) {
    name = strrchr(argv[0], '/') ? strrchr(argv[0], '/') + 1 : argv[0];
    unsigned how = !strcmp(name, "halt")       ? RB_HALT_SYSTEM
                   : !strcmp(name, "poweroff") ? RB_POWER_OFF
                   : !strcmp(name, "reboot")   ? RB_AUTOBOOT
                                               : 0;
    bool force = false;
    int c;
    const char *opts = how ? "f" : "hPpr";
    while ((c = getopt(argc, argv, opts)) != -1) {
        switch (c) {
        case 'f':
            force = true;
            break;
        case 'h':
            how = RB_HALT_SYSTEM;
            break;
        case 'p':
        case 'P':
            how = RB_POWER_OFF;
            break;
        case 'r':
            how = RB_AUTOBOOT;
            break;
        default:
            return usage();
        }
    }

    // Shutdown time
    long delay = 0;
    if (!strcmp(name, "shutdown")) {
        if (!how || optind >= argc || (delay = delay_of(argv[optind])) < 0) {
            return usage();
        }
        optind++;
    } else if (optind != argc || !how) {
        return usage();
    }
    if (geteuid() != 0) {
        fprintf(stderr, "%s: must be root\n", name);
        return 1;
    }
    if (delay) {
        printf("shutdown: in %ld seconds%s%s\n", delay,
               optind < argc ? ": " : "", optind < argc ? argv[optind] : "");
        fflush(stdout);
        sleep((unsigned)delay);
    }

    // Force reboot
    if (force) {
        sync();
        reboot((int)how);
        fprintf(stderr, "%s: %s\n", name, strerror(errno));
        return 1;
    }
    int sig = how == RB_HALT_SYSTEM ? SIGUSR1
              : how == RB_POWER_OFF ? SIGUSR2
                                    : SIGTERM;
    if (kill(1, sig) != 0) {
        fprintf(stderr, "%s: init: %s\n", name, strerror(errno));
        return 1;
    }
    return 0;
}
