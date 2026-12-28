#include <curses.h>
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <term.h>
#include <unistd.h>

static int out(int c) { return putchar(c); }

static int string_cap(const char *name) {
    char *s = tigetstr(name);
    if (s && s != (char *)-1) {
        tputs(s, 1, out);
        return 0;
    }
    return 1;
}

static int terminal(void) {
    if (isatty(STDOUT_FILENO)) {
        return STDOUT_FILENO;
    }
    int fd = open("/dev/tty", O_RDWR | O_CLOEXEC);
    return fd < 0 ? STDOUT_FILENO : fd;
}

int main(int argc, char **argv) {
    // Parse the options; set up the terminal
    const char *type = getenv("TERM");
    int c, status = 0;
    while ((c = getopt(argc, argv, "T:")) != -1) {
        if (c != 'T') {
            fputs("usage: tput [-T type] operand...\n", stderr);
            return 2;
        }
        type = optarg;
    }
    if (optind == argc) {
        fputs("usage: tput [-T type] operand...\n", stderr);
        return 2;
    }
    int e;
    if (!type || !*type || setupterm((char *)type, terminal(), &e) != OK) {
        warnx("%s: unknown terminal", type ? type : "(no TERM)");
        return 3;
    }

    // Print each capability
    for (int i = optind; i < argc; i++) {
        const char *op = argv[i];
        if (!strcmp(op, "clear")) {
            status = string_cap("clear");
        } else if (!strcmp(op, "init") || !strcmp(op, "reset")) {
            const char *seq[] = {op[0] == 'i' ? "is1" : "rs1",
                                 op[0] == 'i' ? "is2" : "rs2",
                                 op[0] == 'i' ? "is3" : "rs3"};
            for (int k = 0; k < 3; k++) {
                string_cap(seq[k]);
            }
            status = 0;
        } else if (tigetflag((char *)op) >= 0) {
            status = tigetflag((char *)op) ? 0 : 1;
        } else if (tigetnum((char *)op) != -2) {
            printf("%d\n", tigetnum((char *)op));
            status = 0;
        } else {
            char *s = tigetstr((char *)op);
            if (s == (char *)-1) {
                warnx("%s: no such capability", op);
                return 4;
            }

            // Read the numbers after it; write it with them
            long p[9] = {0};
            int np = 0;
            while (np < 9 && i + 1 < argc) {
                char *end;
                long v = strtol(argv[i + 1], &end, 10);
                if (*end || !*argv[i + 1]) {
                    break;
                }
                p[np++] = v, i++;
            }
            if (!s) {
                status = 1;
                continue;
            }
            char *r = np ? tparm(s, p[0], p[1], p[2], p[3], p[4], p[5], p[6],
                                 p[7], p[8])
                         : s;
            tputs(r ? r : s, 1, out);
            status = 0;
        }
    }
    fflush(stdout);
    return status;
}
