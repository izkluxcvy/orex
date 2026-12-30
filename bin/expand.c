#include <err.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>

#include "number.h"

static long *stops;
static size_t nstops;
static long every = 8;
static int unexp, all;

static void tablist(const char *s) {
    char *copy = strdup(s), *save;
    for (char *t = strtok_r(copy, ", \t", &save); t;
         t = strtok_r(NULL, ", \t", &save)) {
        const char *e;
        long v = parse_number(t, 1, 0x7fffffff, &e);
        if (e || (nstops && v <= stops[nstops - 1])) {
            errx(1, "%s: bad tab list", s);
        }
        stops = realloc(stops, (nstops + 1) * sizeof *stops);
        if (!stops) {
            err(1, NULL);
        }
        stops[nstops++] = v;
    }
    free(copy);
    if (!nstops) {
        errx(1, "an empty tab list");
    }
    if (nstops == 1) {
        every = stops[0], nstops = 0;
    }
}

static long next_stop(long col) {
    if (!nstops) {
        return (col / every + 1) * every;
    }
    for (size_t i = 0; i < nstops; i++) {
        if (stops[i] > col) {
            return stops[i];
        }
    }
    return -1;
}

static size_t copy_char(const char *s, long *col) {
    wchar_t wc;
    mbstate_t ms = {0};
    size_t k = mbrtowc(&wc, s, strlen(s), &ms);
    if (*s == '\b') {
        *col -= *col > 0;
    } else if (k == 0 || k > strlen(s)) {
        k = 1, ++*col; // not a character: a byte, a column
    } else {
        int w = wcwidth(wc);
        *col += w < 0 ? 1 : w;
    }
    fwrite(s, 1, k, stdout);
    return k;
}

static void expand(FILE *f) {
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        long col = 0;
        for (const char *p = line; *p;) {
            if (*p != '\t') {
                p += copy_char(p, &col);
                continue;
            }
            long s = next_stop(col);
            s = s < 0 ? col + 1 : s; // past the last stop: one space
            for (; col < s; col++) {
                putchar(' ');
            }
            p++;
        }
    }
    free(line);
}

static int is_stop(long col) {
    if (col <= 0) {
        return 0;
    }
    if (!nstops) {
        return col % every == 0;
    }
    for (size_t i = 0; i < nstops; i++) {
        if (stops[i] == col) {
            return 1;
        }
    }
    return 0;
}

static void unexpand(FILE *f) {
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) {
        long col = 0, start = 0; // the run: from start to col
        int in_run = 0, had_tab = 0, leading = 1;
        for (const char *p = line;;) {
            // Blanks: in a run, put a tab at each stop
            int blank = (*p == ' ' || *p == '\t') && (leading || all);
            if (blank) {
                if (!in_run) {
                    in_run = 1, start = col, had_tab = 0;
                }
                if (*p == '\t') {
                    long s = next_stop(col);
                    if (s < 0) { // past the last stop: the tab stays
                        for (; start < col; start++) {
                            putchar(' ');
                        }
                        putchar('\t');
                        col++, start = col, p++;
                        continue;
                    }
                    col = s, had_tab = 1;
                } else {
                    col++;
                }
                if (is_stop(col)) {
                    putchar(col - start > 1 || had_tab ? '\t' : ' ');
                    start = col, had_tab = 0;
                }
                p++;
                continue;
            }

            // The run ends: print the rest of it as spaces
            if (in_run) {
                for (; start < col; start++) {
                    putchar(' ');
                }
                in_run = 0;
            }

            // The end of the line
            if (!*p) {
                break;
            }

            // Copy other characters as they are
            if (*p != '\n') {
                leading = 0;
            }
            p += copy_char(p, &col);
        }
    }
    free(line);
}

int main(int argc, char **argv) {
    // Choose expand or unexpand; parse the options
    const char *name = strrchr(argv[0], '/');
    unexp = !strcmp(name ? name + 1 : argv[0], "unexpand");
    setlocale(LC_ALL, "");
    int c;
    while ((c = getopt(argc, argv, unexp ? "at:" : "t:")) != -1) {
        switch (c) {
        case 'a':
            all = 1;
            break;
        case 't':
            tablist(optarg), all = unexp;
            break;
        default:
            fputs(unexp ? "usage: unexpand [-a | -t tablist] [file...]\n"
                        : "usage: expand [-t tablist] [file...]\n",
                  stderr);
            return 1;
        }
    }

    // Expand each file
    int status = 0;
    for (int i = optind; i < argc || i == optind; i++) {
        const char *fn = i < argc ? argv[i] : "-";
        FILE *f = strcmp(fn, "-") ? fopen(fn, "r") : stdin;
        if (!f) {
            warn("%s", fn);
            status = 1;
            continue;
        }
        unexp ? unexpand(f) : expand(f);
        if (ferror(f)) {
            warn("%s", fn);
            status = 1;
        }
        if (f != stdin) {
            fclose(f);
        }
    }
    return fflush(stdout) ? 1 : status;
}
