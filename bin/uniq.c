#include <ctype.h>
#include <err.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "number.h"

static long fields, chars;

static const char *key(const char *s, size_t *len) {
    const char *p = s, *end = s + *len;
    for (long f = 0; f < fields; f++) {
        while (p < end && isblank((unsigned char)*p)) {
            p++;
        }
        while (p < end && !isblank((unsigned char)*p)) {
            p++;
        }
    }
    for (long k = 0; k < chars && p < end; k++) {
        int n = mblen(p, end - p);
        p += n > 0 ? n : 1;
    }
    *len = end - p;
    return p;
}

static long number(const char *s) {
    const char *e;
    long n = parse_number(s, 0, 0x7fffffff, &e);
    if (e) {
        errx(1, "%s: bad number", s);
    }
    return n;
}

int main(int argc, char **argv) {
    // Parse the options; open the input and output
    setlocale(LC_ALL, "");
    int count = 0, dups = 0, uniques = 0, c;
    while ((c = getopt(argc, argv, "cduf:s:")) != -1) {
        switch (c) {
        case 'c':
            count = 1;
            break;
        case 'd':
            dups = 1;
            break;
        case 'u':
            uniques = 1;
            break;
        case 'f':
            fields = number(optarg);
            break;
        case 's':
            chars = number(optarg);
            break;
        default:
            goto usage;
        }
    }
    if (argc - optind > 2 || (count && (dups || uniques))) {
    usage:
        fputs("usage: uniq [-c|-d|-u] [-f fields] [-s char] [input_file "
              "[output_file]]\n",
              stderr);
        return 1;
    }
    FILE *in = stdin, *out = stdout;
    if (argc > optind && strcmp(argv[optind], "-") &&
        !(in = fopen(argv[optind], "r"))) {
        err(1, "%s", argv[optind]);
    }
    if (argc > optind + 1 && !(out = fopen(argv[optind + 1], "w"))) {
        err(1, "%s", argv[optind + 1]);
    }

    // Compare each line with the last
    char *prev = NULL, *line = NULL;
    size_t pcap = 0, lcap = 0, plen = 0;
    long times = 0;
    for (;;) {
        // Read a line; is it the same as the last?
        ssize_t n = getline(&line, &lcap, in);
        size_t llen = n > 0 ? (size_t)n - (line[n - 1] == '\n') : 0;
        int same = 0;
        if (n > 0 && times) {
            size_t a = plen, b = llen;
            const char *ka = key(prev, &a), *kb = key(line, &b);
            same = a == b && !memcmp(ka, kb, a);
        }
        if (same) {
            times++;
            continue;
        }

        // A run has ended: print it if it is wanted
        if (times && (!(dups || uniques) || (dups && times > 1) ||
                      (uniques && times == 1))) {
            if (count) {
                fprintf(out, "%ld ", times);
            }
            fwrite(prev, 1, plen, out);
            fputc('\n', out);
        }
        if (n <= 0) {
            break;
        }

        // Keep the line: a new run starts
        char *old = prev;
        size_t ocap = pcap;
        prev = line, pcap = lcap, plen = llen, times = 1;
        line = old, lcap = ocap;
    }
    if (ferror(in)) {
        err(1, "%s", in == stdin ? "stdin" : argv[optind]);
    }
    return fflush(out) ? 1 : 0;
}
