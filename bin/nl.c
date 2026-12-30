#include <err.h>
#include <limits.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "number.h"

struct style {
    char type; // a, t, n or p
    regex_t re;
};

static struct style sect[3] = {
    {.type = 'n'}, {.type = 't'}, {.type = 'n'}}; // header, body, footer
static char delim[3] = "\\:";
static long incr = 1, blanks = 1, start = 1, width = 6;
static const char *fmt = "rn", *sep = "\t";
static int restart = 1;

static void style(struct style *s, const char *arg) {
    s->type = arg[0];
    if (arg[0] == 'p') {
        if (regcomp(&s->re, arg + 1, REG_NOSUB)) {
            errx(1, "%s: bad expression", arg + 1);
        }
    } else if (!strchr("atn", arg[0]) || arg[1]) {
        errx(1, "%s: bad type", arg);
    }
}

static long number(const char *s, long min) {
    const char *e;
    long n = parse_number(s, min, INT_MAX, &e);
    if (e) {
        errx(1, "%s: bad number", s);
    }
    return n;
}

int main(int argc, char **argv) {
    // Parse the options
    int c;
    while ((c = getopt(argc, argv, "pb:d:f:h:i:l:n:s:v:w:")) != -1) {
        switch (c) {
        case 'p':
            restart = 0;
            break;
        case 'b':
            style(&sect[1], optarg);
            break;
        case 'f':
            style(&sect[2], optarg);
            break;
        case 'h':
            style(&sect[0], optarg);
            break;
        case 'd':
            if (optarg[0]) {
                delim[0] = optarg[0];
            }
            if (optarg[0] && optarg[1]) {
                delim[1] = optarg[1];
            }
            break;
        case 'i':
            incr = number(optarg, INT_MIN);
            break;
        case 'l':
            blanks = number(optarg, 1);
            break;
        case 'n':
            if (strcmp(optarg, "ln") && strcmp(optarg, "rn") &&
                strcmp(optarg, "rz")) {
                errx(1, "%s: bad format", optarg);
            }
            fmt = optarg;
            break;
        case 's':
            sep = optarg;
            break;
        case 'v':
            start = number(optarg, INT_MIN);
            break;
        case 'w':
            width = number(optarg, 1);
            break;
        default:
            fputs(
                "usage: nl [-p] [-b type] [-d delim] [-f type] [-h type] [-i "
                "incr] [-l num]\n"
                "          [-n format] [-s sep] [-v start] [-w width] [file]\n",
                stderr);
            return 1;
        }
    }
    if (argc - optind > 1) {
        errx(1, "one file at most");
    }

    // Open the file
    FILE *f = stdin;
    if (argc > optind && strcmp(argv[optind], "-") &&
        !(f = fopen(argv[optind], "r"))) {
        err(1, "%s", argv[optind]);
    }

    // Number each line as its section says
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    long num = start, run = 0; // run: blank lines in a row
    int cur = 1;
    while ((n = getline(&line, &cap, f)) > 0) {
        if (line[n - 1] == '\n') {
            line[--n] = 0;
        }

        // A section's start: \:\:\: a header, \:\: a body, \: a footer
        int k = 0;
        while (2 * k + 1 < n && line[2 * k] == delim[0] &&
               line[2 * k + 1] == delim[1]) {
            k++;
        }
        if (k >= 1 && k <= 3 && n == 2 * k) {
            cur = 3 - k;
            if (restart) { // at every delimiter, as POSIX has it
                num = start;
            }
            putchar('\n');
            run = 0;
            continue;
        }

        // Is it to be numbered?
        const struct style *s = &sect[cur];
        int yes = 0;
        if (s->type == 'a') {
            if (n) {
                yes = 1, run = 0;
            } else if (++run == blanks) {
                yes = 1, run = 0;
            }
        } else if (s->type == 't') {
            yes = n > 0;
        } else if (s->type == 'p') {
            yes = !regexec(&s->re, line, 0, NULL, 0);
        }

        // Print it, with its number or as much space
        if (yes) {
            if (!strcmp(fmt, "ln")) {
                printf("%-*ld", (int)width, num);
            } else if (!strcmp(fmt, "rz")) {
                printf("%0*ld", (int)width, num);
            } else {
                printf("%*ld", (int)width, num);
            }
            printf("%s%s\n", sep, line);
            num += incr;
        } else {
            printf("%*s%s\n", (int)(width + (long)strlen(sep)), "", line);
        }
    }
    if (ferror(f)) {
        err(1, "%s", f == stdin ? "stdin" : argv[optind]);
    }
    return fflush(stdout) ? 1 : 0;
}
