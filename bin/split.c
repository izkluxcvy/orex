#include <err.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "number.h"

static const char *prefix = "x";
static long suffix = 2;
static long long files;

static FILE *next_file(void) {
    char name[4096];
    long long k = files++, max = 1;

    // Count how many names there are
    for (long i = 0; i < suffix; i++) {
        max *= 26;
        if (max > 1000000000000LL) {
            break;
        }
    }
    if (k >= max) {
        errx(1, "too many files: the suffix is too short");
    }

    // Write the prefix, then the letters
    int len = snprintf(name, sizeof name, "%s", prefix);
    if (len < 0 || (size_t)len + (size_t)suffix >= sizeof name) {
        errno = ENAMETOOLONG; // the letters would land past name's end
        err(1, "%s", prefix);
    }
    for (long i = suffix - 1; i >= 0; i--) {
        name[len + i] = 'a' + k % 26;
        k /= 26;
    }

    // Open it
    name[len + suffix] = 0;
    FILE *f = fopen(name, "w");
    if (!f) {
        err(1, "%s", name);
    }
    return f;
}

static void finish(FILE *f) {
    if (ferror(f) | fclose(f)) {
        err(1, "write");
    }
}

static long long number(const char *s, long long unit, long long max,
                        const char *what) {
    const char *e;
    long long n = parse_number(s, 1, max / unit, &e);
    if (e) {
        errx(1, "%s: bad %s", s, what);
    }
    return n * unit;
}

int main(int argc, char **argv) {
    // Parse the options
    long long lines = 1000, bytes = 0;
    int c;
    while ((c = getopt(argc, argv, "l:a:b:")) != -1) {
        switch (c) {
        case 'l':
            lines = number(optarg, 1, LLONG_MAX, "line count");
            break;
        case 'a':
            suffix = number(optarg, 1, 100, "suffix length");
            break;
        case 'b': {
            size_t len = strlen(optarg);
            char last = len ? optarg[len - 1] : 0;
            long long unit = last == 'k' ? 1024 : last == 'm' ? 1048576 : 1;
            if (unit > 1) {
                optarg[len - 1] = 0;
            }
            bytes = number(optarg, unit, LLONG_MAX, "byte count");
            break;
        }
        default:
            goto usage;
        }
    }
    if (argc - optind > 2) {
    usage:
        fputs("usage: split [-l line_count] [-a suffix_length] [file [name]]\n"
              "       split -b n[k|m] [-a suffix_length] [file [name]]\n",
              stderr);
        return 1;
    }

    // Open the input; take the prefix
    FILE *in = stdin;
    if (argc > optind && strcmp(argv[optind], "-") &&
        !(in = fopen(argv[optind], "r"))) {
        err(1, "%s", argv[optind]);
    }
    if (argc > optind + 1) {
        prefix = argv[optind + 1];
    }

    // Copy byte by byte, a new file at each limit
    FILE *out = NULL;
    long long done = 0;
    int ch;
    while ((ch = getc(in)) != EOF) {
        if (!out) {
            out = next_file(), done = 0;
        }
        putc(ch, out);
        if (bytes ? ++done == bytes : (ch == '\n' && ++done == lines)) {
            finish(out);
            out = NULL;
        }
    }
    if (out) {
        finish(out);
    }
    if (ferror(in)) {
        err(1, "%s", in == stdin ? "stdin" : argv[optind]);
    }
    return 0;
}
