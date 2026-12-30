#include <err.h>
#include <limits.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

#include "number.h"

static struct range {
    long lo, hi; // positions from 1, both ends in it
} *ranges;
static size_t nranges;
static char mode;
static int nosplit, only_delim;
static const char *delim; // one character, of ndelim bytes
static size_t ndelim;

static int wanted(long pos) {
    for (size_t i = 0; i < nranges; i++) {
        if (ranges[i].lo <= pos && pos <= ranges[i].hi) {
            return 1;
        }
    }
    return 0;
}

static void parse_list(const char *s) {
    char *copy = strdup(s), *save;
    for (char *tok = strtok_r(copy, ", \t", &save); tok;
         tok = strtok_r(NULL, ", \t", &save)) {
        // Read a number, or a range
        const char *e1 = NULL, *e2 = NULL;
        char *dash = strchr(tok, '-');
        struct range r = {1, LONG_MAX};
        if (dash) {
            *dash = 0;
        }
        if (!dash || *tok) {
            r.lo = parse_number(tok, 1, LONG_MAX, &e1);
        }
        if (!dash) {
            r.hi = r.lo;
        } else if (dash[1]) {
            r.hi = parse_number(dash + 1, r.lo, LONG_MAX, &e2);
        }
        if (e1 || e2 || (dash && !*tok && !dash[1])) {
            errx(1, "%s: bad list", s);
        }

        // Keep it
        ranges = realloc(ranges, (nranges + 1) * sizeof *ranges);
        if (!ranges) {
            err(1, NULL);
        }
        ranges[nranges++] = r;
    }
    if (!nranges) {
        errx(1, "an empty list");
    }
    free(copy);
}

static void cut_line(char *line, size_t len) {
    if (mode == 'f') {
        // -f: no delimiter: print the line as it is, or not at all
        if (!memmem(line, len, delim, ndelim)) {
            if (!only_delim) {
                fwrite(line, 1, len, stdout);
                putchar('\n');
            }
            return;
        }

        // Print the chosen fields, a delimiter between
        const char *p = line, *end = line + len;
        int first = 1;
        for (long field = 1; p; field++) {
            const char *d = memmem(p, end - p, delim, ndelim);
            if (wanted(field)) {
                if (!first) {
                    fwrite(delim, 1, ndelim, stdout);
                }
                fwrite(p, 1, (d ? d : end) - p, stdout);
                first = 0;
            }
            p = d ? d + ndelim : NULL;
        }
    } else if (mode == 'b') {
        for (size_t i = 0; i < len;) {
            size_t k = 1;
            if (nosplit) { // a character only if every byte of it is chosen
                mbstate_t ms = {0};
                size_t m = mbrlen(line + i, len - i, &ms);
                k = m == 0 || m > len - i ? 1 : m;
                int all = 1;
                for (size_t j = 0; j < k; j++) {
                    all &= wanted(i + j + 1);
                }
                if (all) {
                    fwrite(line + i, 1, k, stdout);
                }
            } else if (wanted((long)i + 1)) {
                putchar(line[i]);
            }
            i += k;
        }
    } else {
        long pos = 1;
        mbstate_t ms = {0};
        for (size_t i = 0; i < len; pos++) {
            size_t m = mbrlen(line + i, len - i, &ms);
            if (m == 0 || m > len - i) {
                m = 1, memset(&ms, 0, sizeof ms);
            }
            if (wanted(pos)) {
                fwrite(line + i, 1, m, stdout);
            }
            i += m;
        }
    }
    putchar('\n');
}

int main(int argc, char **argv) {
    // Parse the options
    int c;
    setlocale(LC_ALL, "");
    while ((c = getopt(argc, argv, "b:c:f:d:ns")) != -1) {
        switch (c) {
        case 'b':
        case 'c':
        case 'f':
            if (mode) {
                errx(1, "only one of -b, -c and -f");
            }
            mode = c;
            parse_list(optarg);
            break;
        case 'd':
            delim = optarg, ndelim = strlen(optarg);
            if (!ndelim || mblen(delim, ndelim) != (int)ndelim) {
                errx(1, "the delimiter is one character");
            }
            break;
        case 'n':
            nosplit = 1;
            break;
        case 's':
            only_delim = 1;
            break;
        default:
            goto usage;
        }
    }
    if (!mode || ((only_delim || delim) && mode != 'f')) {
    usage:
        fputs("usage: cut -b list [-n] | -c list | -f list [-d delim] [-s] "
              "[file...]\n",
              stderr);
        return 1;
    }
    if (!delim) {
        delim = "\t", ndelim = 1;
    }

    // Cut each file
    int status = 0;
    char *line = NULL;
    size_t cap = 0;
    for (int i = optind; i < argc || i == optind; i++) {
        const char *name = i < argc ? argv[i] : "-";
        FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!f) {
            warn("%s", name);
            status = 1;
            continue;
        }
        ssize_t n;
        while ((n = getline(&line, &cap, f)) > 0) {
            cut_line(line, (size_t)n - (line[n - 1] == '\n'));
        }
        if (ferror(f)) {
            warn("%s", name);
            status = 1;
        }
        if (f != stdin) {
            fclose(f);
        }
    }
    if (fflush(stdout)) {
        err(1, "stdout");
    }
    return status;
}
