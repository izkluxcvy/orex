#include <err.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int sysv;

static int sum(FILE *f, const char *name) {
    // Compute both sums at once
    unsigned long long n = 0;
    unsigned bsd = 0;
    unsigned long long all = 0;
    int c;
    while ((c = getc(f)) != EOF) {
        bsd = (((bsd >> 1) | (bsd << 15)) + (unsigned)c) &
              0xffff; // rotated right, then added
        all += (unsigned)c;
        n++;
    }
    if (ferror(f)) {
        warn("%s", name ? name : "stdin");
        return 1;
    }

    // Print SysV's or BSD's
    if (sysv) {
        unsigned r =
            (all & 0xffff) + ((all & 0xffffffff) >> 16); // folded to 16 bits
        printf("%u %llu", (r & 0xffff) + (r >> 16), (n + 511) / 512);
    } else {
        printf("%05u %5llu", bsd, (n + 1023) / 1024);
    }
    printf(name ? " %s\n" : "\n", name);
    return 0;
}

int main(int argc, char **argv) {
    int c;
    while ((c = getopt(argc, argv, "rs")) != -1) {
        switch (c) {
        case 'r':
            sysv = 0;
            break;
        case 's':
            sysv = 1;
            break;
        default:
            fputs("usage: sum [-r|-s] [file...]\n", stderr);
            return 1;
        }
    }
    int status = 0;
    for (int i = optind; i < argc || i == optind; i++) {
        const char *name = i < argc ? argv[i] : NULL;
        FILE *f = name && strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!f) {
            warn("%s", name);
            status = 1;
            continue;
        }
        status |= sum(f, name);
        if (f != stdin) {
            fclose(f);
        }
    }
    return fflush(stdout) ? 1 : status;
}
