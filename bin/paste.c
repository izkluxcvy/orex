#include <err.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char (*delims)[MB_LEN_MAX + 1]; // each a character, or "" for none
static size_t ndelims;

static void read_delims(const char *s) {
    delims = calloc(strlen(s) + 1, sizeof *delims);
    if (!delims) {
        err(1, NULL);
    }
    while (*s) {
        char *d = delims[ndelims++];
        if (*s == '\\' && s[1]) {
            d[0] = s[1] == 'n'   ? '\n'
                   : s[1] == 't' ? '\t'
                   : s[1] == '0' ? 0
                                 : s[1];
            s += 2;
        } else {
            int k = mblen(s, MB_CUR_MAX);
            memcpy(d, s, k = k > 0 ? k : 1);
            s += k;
        }
    }
    if (!ndelims) {
        errx(1, "no delimiters");
    }
}

static void delim(size_t i) { fputs(delims[i % ndelims], stdout); }

static FILE *open_file(const char *name) {
    if (!strcmp(name, "-")) {
        return stdin;
    }
    FILE *f = fopen(name, "r");
    if (!f) {
        err(1, "%s", name);
    }
    return f;
}

int main(int argc, char **argv) {
    // Parse the options; read the delimiters
    setlocale(LC_ALL, "");
    const char *list = "\t";
    int serial = 0, c;
    while ((c = getopt(argc, argv, "sd:")) != -1) {
        switch (c) {
        case 's':
            serial = 1;
            break;
        case 'd':
            list = optarg;
            break;
        default:
            fputs("usage: paste [-s] [-d list] file...\n", stderr);
            return 1;
        }
    }
    read_delims(list);

    // Serially: join each file into a line
    int n = argc - optind;
    if (!n) {
        argv[--optind] = "-", n = 1;
    }
    char *line = NULL;
    size_t cap = 0;
    if (serial) {
        for (int i = 0; i < n; i++) {
            FILE *f = open_file(argv[optind + i]);
            ssize_t k;
            size_t count = 0;
            while ((k = getline(&line, &cap, f)) > 0) {
                if (count) {
                    delim(count - 1);
                }
                fwrite(line, 1, (size_t)k - (line[k - 1] == '\n'), stdout);
                count++;
            }
            putchar('\n');
            if (ferror(f)) {
                err(1, "%s", argv[optind + i]);
            }
            if (f != stdin) {
                fclose(f);
            }
        }
        return fflush(stdout) ? 1 : 0;
    }

    // Else join a line from each, side by side
    FILE **fs = calloc(n, sizeof *fs);
    char **lines = calloc(n, sizeof *lines);
    size_t *caps = calloc(n, sizeof *caps);
    ssize_t *lens = calloc(n, sizeof *lens);
    if (!fs || !lines || !caps || !lens) {
        err(1, NULL);
    }
    for (int i = 0; i < n; i++) {
        fs[i] = open_file(
            argv[optind + i]); // "-" more than once reads stdin in turn
    }
    for (;;) { // a line from each, then out only if any had one
        int live = 0;
        for (int i = 0; i < n; i++) {
            lens[i] = fs[i] ? getline(&lines[i], &caps[i], fs[i]) : -1;
            if (lens[i] > 0) {
                live = 1;
            } else if (fs[i]) {
                if (ferror(fs[i])) {
                    err(1, "%s", argv[optind + i]);
                }
                if (fs[i] != stdin) {
                    fclose(fs[i]);
                }
                fs[i] = NULL;
            }
        }
        if (!live) {
            break;
        }
        for (int i = 0; i < n; i++) {
            if (i) {
                delim((size_t)i - 1);
            }
            if (lens[i] > 0) {
                fwrite(lines[i], 1,
                       (size_t)lens[i] - (lines[i][lens[i] - 1] == '\n'),
                       stdout);
            }
        }
        putchar('\n');
    }
    return fflush(stdout) ? 1 : 0;
}
