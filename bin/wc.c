#include <err.h>
#include <locale.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

static bool lines, words, bytes, chars;
static long long total[3];

static void count(FILE *f, long long n[3]) {
    bool in_word = 0;

    // Count bytes
    if (!chars) {
        int c;
        while ((c = getc(f)) != EOF) {
            n[2]++;
            n[0] += c == '\n';
            bool space = c == ' ' || (c >= '\t' && c <= '\r');
            n[1] += !space && !in_word;
            in_word = !space;
        }
        return;
    }

    // Count characters
    mbstate_t ms = {0};
    int part = 0;
    int c;
    while ((c = getc(f)) != EOF) {
        char ch = c;
        wchar_t wc;
        size_t r = mbrtowc(&wc, &ch, 1, &ms);
        if (r == (size_t)-1) {
            memset(&ms, 0, sizeof(ms));
            n[2] += part;
            r = part ? mbrtowc(&wc, &ch, 1, &ms) : r;
            part = 0;
        }
        if (r == (size_t)-2) {
            part++;
            continue;
        }
        if (r == (size_t)-1) {
            memset(&ms, 0, sizeof(ms));
            wc = c;
        }
        part = 0;
        n[2]++;
        n[0] += wc == '\n';
        bool space = iswspace(wc);
        n[1] += !space && !in_word;
        in_word = !space;
    }
    n[2] += part;
}

static void show(const long long n[3], const char *name) {
    const char *sep = "";
    if (lines) {
        printf("%s%lld", sep, n[0]);
        sep = " ";
    }
    if (words) {
        printf("%s%lld", sep, n[1]);
        sep = " ";
    }
    if (bytes || chars) {
        printf("%s%lld", sep, n[2]);
        sep = " ";
    }
    if (name) {
        printf(" %s", name);
    }
    putchar('\n');
}

int main(int argc, char *argv[]) {
    // Parse options
    setlocale(LC_ALL, "");
    int c;
    while ((c = getopt(argc, argv, "cmlw")) != -1) {
        switch (c) {
        case 'c':
            bytes = true;
            chars = false;
            break;
        case 'm':
            chars = true;
            bytes = false;
            break;
        case 'l':
            lines = true;
            break;
        case 'w':
            words = true;
            break;
        default:
            fputs("usage: wc [-c|-m] [-lw] [file...]\n", stderr);
            return 1;
        }
    }
    if (!lines && !words && !bytes && !chars) {
        lines = words = bytes = true;
    }
    if (optind == argc) {
        long long n[3] = {0};
        count(stdin, n);
        show(n, nullptr);
        if (ferror(stdin)) {
            err(1, "stdin");
        }
        return fflush(stdout) ? 1 : 0;
    }

    // Count files
    int status = 0;
    for (int i = optind; i < argc; i++) {
        FILE *f = strcmp(argv[i], "-") ? fopen(argv[i], "r") : stdin;
        if (!f) {
            warn("%s", argv[i]);
            status = 1;
            continue;
        }
        long long n[3] = {0};
        count(f, n);
        if (ferror(f)) {
            warn("%s", argv[i]);
            status = 1;
        }
        if (f != stdin) {
            fclose(f);
        }
        show(n, argv[i]);
        for (int k = 0; k < 3; k++) {
            total[k] += n[k];
        }
    }
    if (argc - optind > 1) {
        show(total, "total");
    }
    return fflush(stdout) ? 1 : status;
}
