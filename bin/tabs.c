#include <curses.h>
#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <term.h>
#include <unistd.h>

static int out(int c) { return putchar(c); }

static const struct {
    const char *name, *stops;
} canned[] = {{"a", "1,10,16,36,72"},
              {"a2", "1,10,16,40,72"},
              {"c", "1,8,12,16,20,55"},
              {"c2", "1,6,10,14,49"},
              {"c3", "1,6,10,14,18,22,26,30,34,38,42,46,50,54,58,62,67"},
              {"f", "1,7,11,15,19,23"},
              {"p", "1,5,9,13,17,21,25,29,33,37,41,45,49,53,57,61"},
              {"s", "1,10,55"},
              {"u", "1,12,20,44"}};

int main(int argc, char **argv) {
    // Parse the options
    const char *type = getenv("TERM"), *list = nullptr;
    int every = 8, margin = 0;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (!strcmp(a, "-T") && i + 1 < argc) {
            type = argv[++i];
        } else if (!strncmp(a, "-T", 2)) {
            type = a + 2;
        } else if (a[0] == '+' && a[1] == 'm') {
            margin = a[2] ? atoi(a + 2) : 10;
        } else if (a[0] == '-' && a[1] >= '0' && a[1] <= '9' && !a[2]) {
            every = a[1] - '0', list = nullptr;
        } else if (a[0] == '-') {
            size_t k = 0;
            while (k < sizeof canned / sizeof *canned &&
                   strcmp(canned[k].name, a + 1)) {
                k++;
            }
            if (k == sizeof canned / sizeof *canned) {
                fprintf(stderr,
                        "usage: tabs [-n|-a|-a2|-c|-c2|-c3|-f|-p|-s|-u] "
                        "[+m[n]] [-T type]\n"
                        "       tabs [-T type] n1[,n2,...]\n");
                return 1;
            }
            list = canned[k].stops;
        } else {
            list = a;
        }
    }

    // Get the terminal's tbc and hts
    int e;
    if (!type || setupterm((char *)type, STDOUT_FILENO, &e) != OK) {
        errx(1, "%s: unknown terminal", type ? type : "(no TERM)");
    }
    char *tbc = tigetstr("tbc"), *hts = tigetstr("hts");
    if (!tbc || tbc == (char *)-1 || !hts || hts == (char *)-1) {
        errx(1, "%s: the terminal cannot set tab stops", type);
    }

    // Work out the stops
    int stops[160], n = 0, cols = tigetnum("cols") > 0 ? tigetnum("cols") : 80;
    if (list) { // columns from 1; +n is n past the last
        char *copy = strdup(list), *save;
        for (char *t = strtok_r(copy, ", ", &save); t && n < 160;
             t = strtok_r(nullptr, ", ", &save)) {
            int v = t[0] == '+' && n ? stops[n - 1] + atoi(t + 1) : atoi(t);
            if (v < 1 || (n && v <= stops[n - 1])) {
                errx(1, "%s: bad tab list", list);
            }
            stops[n++] = v;
        }
    } else if (every) {
        for (int c = 1 + every; c <= cols && n < 160; c += every) {
            stops[n++] = c;
        }
    }

    // Clear them all; set each
    tputs(tbc, 1, out);
    putchar('\r');
    int col = 1;
    for (int i = 0; i < n; i++) {
        int want = stops[i] + margin;
        if (want > cols) {
            break;
        }
        for (; col < want; col++) {
            putchar(' ');
        }
        tputs(hts, 1, out);
    }
    putchar('\r');
    fflush(stdout);
    return 0;
}
