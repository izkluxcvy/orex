#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int first = 1;

static void asa(FILE *f) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) > 0) {
        if (line[n - 1] == '\n') {
            line[--n] = 0;
        }

        // Move as the first character says, then print the rest
        switch (n ? line[0] : ' ') {
        case '0':
            fputs(first ? "\n" : "\n\n", stdout);
            break; // a blank line first
        case '1':
            fputs(first ? "\f" : "\n\f", stdout);
            break; // a new page
        case '+':
            fputs(first ? "" : "\r", stdout);
            break; // over the last line
        default:
            fputs(first ? "" : "\n", stdout);
        }
        fputs(n ? line + 1 : "", stdout);
        first = 0;
    }
    free(line);
}

int main(int argc, char **argv) {
    int i = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1, status = 0;
    for (int k = i; k < argc || k == i; k++) {
        const char *name = k < argc ? argv[k] : "-";
        FILE *f = strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!f) {
            warn("%s", name);
            status = 1;
            continue;
        }
        asa(f);
        if (ferror(f)) {
            warn("%s", name);
            status = 1;
        }
        if (f != stdin) {
            fclose(f);
        }
    }
    if (!first) {
        putchar('\n');
    }
    return fflush(stdout) ? 1 : status;
}
