#include <ctype.h>
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "number.h"

static long min = 4;
static char fmt;

static void scan(FILE *f) {
    char *buf = malloc((size_t)min + 1);
    if (!buf) {
        err(1, NULL);
    }
    long n = 0;
    long long off = 0, start = 0;
    int c;
    for (;; off++) {
        // Printable: keep it, or print it once there are enough
        c = getc(f);
        if (c != EOF && (isprint(c) || c == '\t')) {
            if (n < min) {
                if (!n) {
                    start = off;
                }
                buf[n++] = c;
                if (n == min) { // long enough: out, and the rest as it comes
                    if (fmt) {
                        printf(fmt == 'd'   ? "%7lld "
                               : fmt == 'o' ? "%7llo "
                                            : "%7llx ",
                               start);
                    }
                    fwrite(buf, 1, n, stdout);
                }
            } else {
                putchar(c);
            }
            continue;
        }

        // Anything else ends the run
        if (n >= min) {
            putchar('\n');
        }
        n = 0;
        if (c == EOF) {
            break;
        }
    }
    free(buf);
}

int main(int argc, char **argv) {
    // Parse the options
    int c;
    while ((c = getopt(argc, argv, "at:n:")) != -1) {
        switch (c) {
        case 'a':
            break; // the whole file is always read
        case 't':
            if (strlen(optarg) != 1 || !strchr("dox", optarg[0])) {
                errx(1, "%s: format is d, o or x", optarg);
            }
            fmt = optarg[0];
            break;
        case 'n': {
            const char *e;
            min = parse_number(optarg, 1, 1 << 20, &e);
            if (e) {
                errx(1, "%s: bad number", optarg);
            }
            break;
        }
        default:
            fputs("usage: strings [-a] [-t format] [-n number] [file...]\n",
                  stderr);
            return 1;
        }
    }

    // Scan each file
    int status = 0;
    for (int i = optind; i < argc || i == optind; i++) {
        const char *name = i < argc ? argv[i] : "-";
        FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!f) {
            warn("%s", name);
            status = 1;
            continue;
        }
        scan(f);
        if (ferror(f)) {
            warn("%s", name);
            status = 1;
        }
        if (f != stdin) {
            fclose(f);
        }
    }
    return fflush(stdout) ? 1 : status;
}
