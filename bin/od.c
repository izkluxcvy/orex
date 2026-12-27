#include <ctype.h>
#include <err.h>
#include <float.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct type {
    char kind; // a c d f o u x
    int size;
    int width; // characters a value takes, without the space before it
};

static struct type types[32];
static int ntypes;
static char abase = 'o';
static long long skip, count = -1;
static int verbose;

static void add_type(char kind, int size) {
    static const int dw[9] = {0, 4, 6, 0, 11, 0, 0, 0, 20}; // signed decimal
    static const int uw[9] = {0, 3, 5, 0, 10, 0, 0, 0, 20}; // unsigned
    static const int ow[9] = {0, 3, 6, 0, 11, 0, 0, 0, 22}; // octal
    static const int xw[9] = {0, 2, 4, 0, 8, 0, 0, 0, 16};  // hex
    if (ntypes == 32) {
        errx(1, "too many types");
    }
    struct type t = {kind, size, 0};
    switch (kind) {
    case 'a':
    case 'c':
        t.size = 1, t.width = 3;
        break;
    case 'd':
        t.width = dw[size];
        break;
    case 'u':
        t.width = uw[size];
        break;
    case 'o':
        t.width = ow[size];
        break;
    case 'x':
        t.width = xw[size];
        break;
    case 'f': // the digits, a sign, a point and an exponent
        t.width = size == 4   ? FLT_DECIMAL_DIG + 6
                  : size == 8 ? DBL_DECIMAL_DIG + 7
                              : LDBL_DECIMAL_DIG + 8;
        break;
    }
    types[ntypes++] = t;
}

static void parse_type(const char *s) {
    while (*s) {
        char k = *s++;
        long size;
        switch (k) {
        case 'a':
        case 'c':
            add_type(k, 1);
            continue;
        case 'f':
            size = 8;
            if (*s == 'F') {
                size = 4, s++;
            } else if (*s == 'D') {
                size = 8, s++;
            } else if (*s == 'L') {
                size = 16, s++;
            } else if (isdigit((unsigned char)*s)) {
                size = strtol(s, (char **)&s, 10);
            }
            if (size != 4 && size != 8 && size != 16) {
                errx(1, "bad size for f");
            }
            add_type(k, size);
            continue;
        case 'd':
        case 'o':
        case 'u':
        case 'x':
            size = 4;
            if (*s == 'C') {
                size = 1, s++;
            } else if (*s == 'S') {
                size = 2, s++;
            } else if (*s == 'I') {
                size = 4, s++;
            } else if (*s == 'L') {
                size = 8, s++;
            } else if (isdigit((unsigned char)*s)) {
                size = strtol(s, (char **)&s, 10);
            }
            if (size != 1 && size != 2 && size != 4 && size != 8) {
                errx(1, "bad size for %c", k);
            }
            add_type(k, size);
            continue;
        default:
            errx(1, "%c: bad type", k);
        }
    }
}

static long long amount(const char *s) {
    char *e;
    long long v = strtoll(s, &e, 0);
    long long unit = *e == 'b'   ? 512
                     : *e == 'k' ? 1024
                     : *e == 'm' ? 1048576
                                 : 1;
    if (e == s || e[unit > 1] || v < 0 || v > LLONG_MAX / unit) {
        errx(1, "%s: bad number", s);
    }
    return v * unit;
}

static const char *names[33] = {
    "nul", "soh", "stx", "etx", "eot", "enq", "ack", "bel", "bs",  "ht",  "nl",
    "vt",  "ff",  "cr",  "so",  "si",  "dle", "dc1", "dc2", "dc3", "dc4", "nak",
    "syn", "etb", "can", "em",  "sub", "esc", "fs",  "gs",  "rs",  "us",  "sp"};

static void value(const struct type *t, const unsigned char *p, int pad) {
    printf("%*s", pad + 1, "");
    unsigned long long u = 0;
    for (int i = t->size - 1; i >= 0 && t->kind != 'f'; i--) { // little endian
        u = u << 8 | p[i];
    }
    switch (t->kind) {
    case 'a': {
        int c = p[0] & 0x7f;
        printf("%3s", c < 33 ? names[c] : c == 127 ? "del" : (char[]){c, 0});
        break;
    }
    case 'c': {
        int c = p[0];
        const char *esc = c == 0      ? "\\0"
                          : c == '\a' ? "\\a"
                          : c == '\b' ? "\\b"
                          : c == '\f' ? "\\f"
                          : c == '\n' ? "\\n"
                          : c == '\r' ? "\\r"
                          : c == '\t' ? "\\t"
                          : c == '\v' ? "\\v"
                                      : NULL;
        if (esc) {
            printf("%3s", esc);
        } else if (isprint(c)) {
            printf("%3c", c);
        } else {
            printf("%03o", c);
        }
        break;
    }
    case 'd': {
        long long v = t->size == 8
                          ? (long long)u
                          : (long long)(u ^ (1ULL << (8 * t->size - 1))) -
                                (1LL << (8 * t->size - 1));
        printf("%*lld", t->width, v);
        break;
    }
    case 'u':
        printf("%*llu", t->width, u);
        break;
    case 'o':
        printf("%0*llo", t->width, u);
        break;
    case 'x':
        printf("%0*llx", t->width, u);
        break;
    case 'f':
        if (t->size == 4) {
            float f;
            memcpy(&f, p, 4);
            printf("%*.*g", t->width, FLT_DECIMAL_DIG, (double)f);
        } else if (t->size == 8) {
            double d;
            memcpy(&d, p, 8);
            printf("%*.*g", t->width, DBL_DECIMAL_DIG, d);
        } else {
            long double d;
            memcpy(&d, p,
                   sizeof d); // 16: x86-64's 80 bits padded, or binary128
            printf("%*.*Lg", t->width, LDBL_DECIMAL_DIG, d);
        }
        break;
    }
}

static char **inputs;
static int ninputs, cur, status;
static FILE *in;

static int next_byte(void) {
    for (;;) {
        // None open: open the next file
        if (!in) {
            if (cur >= ninputs) {
                return EOF;
            }
            const char *name = inputs[cur++];
            in = strcmp(name, "-") ? fopen(name, "r") : stdin;
            if (!in) {
                warn("%s", name);
                status = 1;
                continue;
            }
        }

        // Read a byte from it
        int ch = getc(in);
        if (ch != EOF) {
            return ch;
        }

        // Its end: go on to the next
        if (ferror(in)) {
            warn("%s", inputs[cur - 1]);
            status = 1;
        }
        if (in != stdin) {
            fclose(in);
        }
        in = NULL;
    }
}

static void address(long long a) {
    if (abase == 'n') {
        return;
    }
    printf(abase == 'd' ? "%07lld" : abase == 'x' ? "%06llx" : "%07llo", a);
}

int main(int argc, char **argv) {
    // Parse the options
    int c, old = 0;
    while ((c = getopt(argc, argv, "vA:j:N:t:bcdosx")) != -1) {
        switch (c) {
        case 'v':
            verbose = 1;
            break;
        case 'A':
            if (strlen(optarg) != 1 || !strchr("doxn", optarg[0])) {
                errx(1, "%s: base is d, o, x or n", optarg);
            }
            abase = optarg[0];
            break;
        case 'j':
            skip = amount(optarg);
            break;
        case 'N':
            count = amount(optarg);
            break;
        case 't':
            parse_type(optarg);
            break;
        case 'b':
            add_type('o', 1), old = 1;
            break;
        case 'c':
            add_type('c', 1), old = 1;
            break;
        case 'd':
            add_type('u', 2), old = 1;
            break;
        case 'o':
            add_type('o', 2), old = 1;
            break;
        case 's':
            add_type('d', 2), old = 1;
            break;
        case 'x':
            add_type('x', 2), old = 1;
            break;
        default:
            fputs("usage: od [-v] [-A base] [-j skip] [-N count] [-t type]... "
                  "[file...]\n",
                  stderr);
            return 1;
        }
    }
    if (!ntypes) {
        add_type('o', 2);
    }

    // The old offset operand: od [file] [+]offset[.][b], when it looks like one
    int nfiles = argc - optind;
    if (nfiles >= 1 && nfiles <= 2 &&
        (old || nfiles == 2 || argv[argc - 1][0] == '+')) {
        const char *o = argv[argc - 1];
        if (*o == '+' || (nfiles == 2 && isdigit((unsigned char)*o))) {
            o += *o == '+';
            char *e;
            int dec = strchr(o, '.') != NULL;
            long long v = strtoll(o, &e, dec ? 10 : 8);
            if (*e == '.') {
                e++;
            }
            if (*e == 'b') {
                v *= 512, e++;
            }
            if (!*e && e != o) {
                skip = v, argc--;
            }
        }
    }
    // Find the widest line; the others' fields are spread to match
    int line_width = 0;
    for (int i = 0; i < ntypes; i++) {
        int w = 16 / types[i].size * (types[i].width + 1);
        line_width = w > line_width ? w : line_width;
    }

    // Skip what -j says
    inputs = argv + optind, ninputs = argc - optind;
    if (!ninputs) {
        static char *dash[] = {"-"};
        inputs = dash, ninputs = 1;
    }
    long long addr = 0;
    for (; addr < skip; addr++) {
        if (next_byte() == EOF) {
            errx(1, "cannot skip past the end");
        }
    }

    // Print 16 bytes a line
    unsigned char line[16], prev[16];
    int dup = 0, have_prev = 0;
    for (;;) {
        // Read a line's bytes
        size_t n = 0;
        while (n < 16 && count != 0) {
            int ch = next_byte();
            if (ch == EOF) {
                break;
            }
            line[n++] = ch;
            if (count > 0) {
                count--;
            }
        }
        if (!n) {
            break;
        }

        // The same as the last line: one * for all of them
        if (!verbose && have_prev && n == 16 && !memcmp(line, prev, 16)) {
            if (!dup) {
                puts("*");
            }
            dup = 1;
            addr += 16;
            continue;
        }

        // Print it in each type
        dup = 0;
        for (int t = 0; t < ntypes; t++) {
            if (t == 0) {
                address(addr);
            } else if (abase != 'n') {
                printf("%*s", abase == 'x' ? 6 : 7, "");
            }
            unsigned char padded[32] = {0};
            memcpy(padded, line, n);
            int fields = 16 / types[t].size,
                extra = line_width - fields * (types[t].width + 1);
            for (size_t i = 0, k = 0; i < n; i += types[t].size, k++) {
                int pad =
                    extra * (int)(k + 1) / fields - extra * (int)k / fields;
                value(&types[t], padded + i, pad);
            }
            putchar('\n');
        }
        memcpy(prev, line, 16);
        have_prev = 1;
        addr += n;
        if (n < 16) {
            break;
        }
    }

    // Print where the end is
    address(addr);
    if (abase != 'n') {
        putchar('\n');
    }
    return fflush(stdout) ? 1 : status;
}
