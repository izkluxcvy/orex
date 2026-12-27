#include <err.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static FILE *open_file(const char *name) {
    FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
    if (!f) {
        err(2, "%s", name);
    }
    return f;
}

int main(int argc, char **argv) {
    // Parse the options
    int all = 0, silent = 0, c;
    while ((c = getopt(argc, argv, "ls")) != -1) {
        switch (c) {
        case 'l':
            all = 1;
            break;
        case 's':
            silent = 1;
            break;
        default:
            goto usage;
        }
    }
    if (argc - optind != 2 || (all && silent)) {
    usage:
        fputs("usage: cmp [-l|-s] file1 file2\n", stderr);
        return 2;
    }

    // Compare byte by byte
    const char *n1 = argv[optind], *n2 = argv[optind + 1];
    FILE *a = open_file(n1), *b = open_file(n2);
    long long byte = 1, line = 1;
    int differ = 0, last = 0;
    for (;; byte++) {
        int x = getc(a), y = getc(b);

        // One has ended, or both
        if (x == EOF || y == EOF) {
            if (ferror(a) || ferror(b)) {
                err(2, "%s", ferror(a) ? n1 : n2);
            }
            if (x != y) { // one ended first
                if (!silent) {
                    fflush(stdout);
                    if (byte == 1) {
                        fprintf(stderr, "cmp: EOF on %s which is empty\n",
                                x == EOF ? n1 : n2);
                    } else {
                        fprintf(
                            stderr,
                            "cmp: EOF on %s after byte %lld, in line %lld\n",
                            x == EOF ? n1 : n2, byte - 1,
                            line - (last == '\n'));
                    }
                }
                return 1;
            }
            return fflush(stdout) ? 2 : differ;
        }

        // The bytes differ
        if (x != y) {
            differ = 1;
            if (silent) {
                return 1;
            }
            if (!all) {
                printf("%s %s differ: char %lld, line %lld\n", n1, n2, byte,
                       line);
                return fflush(stdout) ? 2 : 1;
            }
            printf("%lld %o %o\n", byte, x, y);
        }
        if (x == '\n') {
            line++;
        }
        last = x;
    }
}
