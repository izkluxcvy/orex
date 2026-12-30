#include <err.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "number.h"

static long long count(const char *s) {
    const char *e;
    long long n = parse_number(s, 0, 0x7fff'ffff'ffff'ffffLL, &e);
    if (e) {
        errx(1, "%s: bad number", s);
    }
    return n;
}

static int head(FILE *f, bool bytes, long long n) {
    int c;
    while (n > 0 && (c = getc(f)) != EOF) {
        putchar(c);
        if (bytes || c == '\n') {
            n--;
        }
    }
    return ferror(f) ? -1 : 0;
}

int main(int argc, char *argv[]) {
    // Parse options
    long long n = 10;
    bool bytes = false;
    int c;
    if (argc > 1 && argv[1][0] == '-' && argv[1][1] >= '0' &&
        argv[1][1] <= '9') {
        // Handle old-style option: -n
        n = count(argv[1] + 1);
        argv[1] = argv[0];
        argv++;
        argc--;
    }
    while ((c = getopt(argc, argv, "c:n:")) != -1) {
        switch (c) {
        case 'c':
            bytes = true;
            n = count(optarg);
            break;
        case 'n':
            bytes = false;
            n = count(optarg);
            break;
        default:
            fputs("usage: head [-c num|-n num] [file...]\n", stderr);
            return 1;
        }
    }

    // Print files
    int status = 0;
    int nfiles = argc - optind;
    if (!nfiles) {
        return head(stdin, bytes, n) ? 1 : 0;
    }
    for (int i = optind; i < argc; i++) {
        int std = !strcmp(argv[i], "-");
        FILE *f = std ? stdin : fopen(argv[i], "r");
        if (!f) {
            warn("%s", argv[i]);
            status = 1;
            continue;
        }
        if (nfiles > 1) {
            printf("%s==> %s <==\n", i > optind ? "\n" : "",
                   std ? "standard input" : argv[i]);
        }
        if (head(f, bytes, n)) {
            warn("%s", argv[i]);
            status = 1;
        }
        if (!std) {
            fclose(f);
        }
    }
    if (fflush(stdout)) {
        err(1, "stdout");
    }
    return status;
}
