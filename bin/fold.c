#include <err.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

#include "number.h"

static long width = 80;
static int bytes, spaces;

static long advance(const char *s, size_t n, long col, size_t *k) {
    *k = 1;
    if (bytes) {
        return col + 1;
    }
    switch (*s) {
    case '\b':
        return col > 0 ? col - 1 : 0;
    case '\r':
        return 0;
    case '\t':
        return (col / 8 + 1) * 8;
    }
    wchar_t wc;
    mbstate_t ms = {0};
    size_t m = mbrtowc(&wc, s, n, &ms);
    if (m == 0 || m > n) {
        return col + 1; // not a character: a byte, a column
    }
    *k = m;
    int w = wcwidth(wc);
    return col + (w < 0 ? 1 : w);
}

static void fold_line(const char *s, size_t n) {
    size_t start = 0,
           blank = 0; // where the row starts, and what follows its last blank
    long col = 0;
    for (size_t i = 0; i < n;) {
        size_t k;
        long next = advance(s + i, n - i, col, &k);

        // Past the width: print the row, go on from where it was cut
        if (next > width && i > start) {
            size_t cut = blank > start ? blank : i;
            fwrite(s + start, 1, cut - start, stdout);
            putchar('\n');
            start = i = cut, col = 0;
            continue;
        }

        // It fits
        if (spaces && (s[i] == ' ' || s[i] == '\t')) {
            blank = i + k;
        }
        col = next, i += k;
    }
    fwrite(s + start, 1, n - start, stdout);
}

static void fold(FILE *f) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        int nl = line[n - 1] == '\n';
        fold_line(line, n - nl);
        if (nl) {
            putchar('\n');
        }
    }
    free(line);
}

int main(int argc, char **argv) {
    // Parse the options
    setlocale(LC_ALL, "");
    int c;
    while ((c = getopt(argc, argv, "bsw:")) != -1) {
        switch (c) {
        case 'b':
            bytes = 1;
            break;
        case 's':
            spaces = 1;
            break;
        case 'w': {
            const char *e;
            width = parse_number(optarg, 1, 0x7fffffff, &e);
            if (e) {
                errx(1, "%s: bad width", optarg);
            }
            break;
        }
        default:
            fputs("usage: fold [-bs] [-w width] [file...]\n", stderr);
            return 1;
        }
    }

    // Fold each file
    int status = 0;
    for (int i = optind; i < argc || i == optind; i++) {
        const char *name = i < argc ? argv[i] : "-";
        FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!f) {
            warn("%s", name);
            status = 1;
            continue;
        }
        fold(f);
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
