#include <err.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static FILE *open_file(const char *name) {
    FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
    if (!f) {
        err(1, "%s", name);
    }
    return f;
}

static int show[4] = {0, 1, 1, 1};
static ssize_t next(FILE *f, char **line, size_t *cap) {
    ssize_t n = getline(line, cap, f);
    if (n > 0 && (*line)[n - 1] == '\n') {
        (*line)[--n] = 0;
    }
    return n;
}

static void out(int col, const char *s) {
    if (!show[col]) {
        return;
    }
    for (int k = 1; k < col; k++) {
        if (show[k]) {
            putchar('\t');
        }
    }
    puts(s);
}

int main(int argc, char **argv) {
    // Parse the options
    setlocale(LC_ALL, "");
    int c;
    while ((c = getopt(argc, argv, "123")) != -1) {
        if (c == '?') {
            fputs("usage: comm [-123] file1 file2\n", stderr);
            return 1;
        }
        show[c - '0'] = 0;
    }
    if (argc - optind != 2) {
        fputs("usage: comm [-123] file1 file2\n", stderr);
        return 1;
    }

    // Merge the two sorted files
    FILE *a = open_file(argv[optind]), *b = open_file(argv[optind + 1]);
    char *la = NULL, *lb = NULL;
    size_t ca = 0, cb = 0;
    ssize_t na = next(a, &la, &ca), nb = next(b, &lb, &cb);
    while (na >= 0 || nb >= 0) {
        int cmp = na < 0 ? 1 : nb < 0 ? -1 : strcoll(la, lb);
        if (cmp < 0) {
            out(1, la);
            na = next(a, &la, &ca);
        } else if (cmp > 0) {
            out(2, lb);
            nb = next(b, &lb, &cb);
        } else {
            out(3, la);
            na = next(a, &la, &ca), nb = next(b, &lb, &cb);
        }
    }
    if (ferror(a) || ferror(b)) {
        errx(1, "read error");
    }
    return fflush(stdout) ? 1 : 0;
}
