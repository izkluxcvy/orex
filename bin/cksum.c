#include <err.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static uint32_t table[256];

static void make_table(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i << 24;
        for (int k = 0; k < 8; k++) {
            c = c & 0x80000000 ? (c << 1) ^ 0x04c11db7 : c << 1;
        }
        table[i] = c;
    }
}

static int sum(FILE *f, uint32_t *crc, unsigned long long *len) {
    // Add the bytes
    uint32_t c = 0;
    unsigned long long n = 0;
    int ch;
    while ((ch = getc(f)) != EOF) {
        c = (c << 8) ^ table[(c >> 24) ^ (uint8_t)ch];
        n++;
    }
    if (ferror(f)) {
        return -1;
    }

    // Then add the length, the low byte first
    for (unsigned long long k = n; k; k >>= 8) {
        c = (c << 8) ^ table[(c >> 24) ^ (uint8_t)k];
    }
    *crc = ~c, *len = n;
    return 0;
}

int main(int argc, char **argv) {
    make_table();
    int i = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1, status = 0;
    for (int k = i; k < argc || k == i; k++) {
        const char *name = k < argc ? argv[k] : NULL;
        FILE *f = name && strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!f) {
            warn("%s", name);
            status = 1;
            continue;
        }
        uint32_t crc;
        unsigned long long len;
        if (sum(f, &crc, &len)) {
            warn("%s", name ? name : "stdin");
            status = 1;
        } else if (name) {
            printf("%u %llu %s\n", crc, len, name);
        } else {
            printf("%u %llu\n", crc, len);
        }
        if (f != stdin) {
            fclose(f);
        }
    }
    return fflush(stdout) ? 1 : status;
}
