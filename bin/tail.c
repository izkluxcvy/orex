#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "number.h"

static bool bytes, follow, from_start;
static long long n = 10;

static void number(const char *s) {
    from_start = *s == '+';
    if (*s == '+' || *s == '-') {
        s++;
    }
    const char *e;
    n = parse_number(s, 0, 0x7fffffffffffffffLL, &e);
    if (e) {
        errx(1, "%s: bad count", s);
    }
}

static void out(const char *p, size_t k) {
    if (k && fwrite(p, 1, k, stdout) != k) {
        err(1, "stdout");
    }
}

static int from_end(int fd) {
    // Make a buffer
    size_t cap = 65536, len = 0;
    char *buf = malloc(cap);
    if (!buf) {
        err(1, NULL);
    }
    for (;;) {
        // Full: drop what cannot be among the last n
        if (len == cap) {
            size_t keep = len;
            if (bytes) {
                keep = n < (long long)len ? n : len;
            } else {
                long long lines = 0;
                size_t i = len;
                while (i > 0 && lines <= n) {
                    if (buf[--i] == '\n' && i != len - 1) {
                        lines++;
                    }
                }
                keep = lines > n ? len - i - 1 : len;
            }
            if (keep > cap / 2) { // little to drop: more room, or it would soon
                                  // be full again
                cap *= 2;
                char *nb = realloc(buf, cap);
                if (!nb) {
                    err(1, NULL);
                }
                buf = nb;
            } else {
                memmove(buf, buf + len - keep, keep);
                len = keep;
            }
            continue;
        }

        // Read more
        ssize_t r = read(fd, buf + len, cap - len);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            return -1;
        }
        if (r == 0) {
            break;
        }
        len += r;
    }

    // Find where the last n start
    size_t start = 0;
    if (bytes) {
        start = n < (long long)len ? len - (size_t)n : 0;
    } else {
        long long lines = 0;
        size_t i = len;
        while (i > 0) {
            if (buf[i - 1] == '\n' && i != len && ++lines == n) {
                break;
            }
            i--;
        }
        start = n == 0 ? len : i;
    }

    // Print them
    out(buf + start, len - start);
    free(buf);
    return 0;
}

static int skip_start(int fd) {
    long long skip = n > 0 ? n - 1 : 0; // +1 is the first
    char buf[8192];
    ssize_t r;
    while ((r = read(fd, buf, sizeof buf)) != 0) {
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }

        // Skip up to the start
        size_t i = 0;
        while (skip > 0 && i < (size_t)r) {
            if (bytes || buf[i] == '\n') {
                skip--;
            }
            i++;
        }

        // Print the rest
        out(buf + i, (size_t)r - i);
    }
    return 0;
}

int main(int argc, char **argv) {
    // Parse options
    int c;
    if (argc > 1 && (argv[1][0] == '-' || argv[1][0] == '+') &&
        argv[1][1] >= '0' && argv[1][1] <= '9' && (argc == 2 || argc == 3)) {
        char *s = argv[1], *e;
        from_start = *s == '+';
        n = strtoll(s + 1, &e, 10);
        for (; *e; e++) {
            if (*e == 'c' || *e == 'b') {
                bytes = 1;
                n *= *e == 'b' ? 512 : 1;
            } else if (*e == 'f') {
                follow = 1;
            } else if (*e != 'l') {
                errx(1, "%s: bad option", s);
            }
        }
        argv[1] = argv[0], argv++, argc--;
        optind = 1;
        goto files;
    }
    while ((c = getopt(argc, argv, "fc:n:")) != -1) {
        switch (c) {
        case 'f':
            follow = true;
            break;
        case 'c':
            bytes = true, number(optarg);
            break;
        case 'n':
            bytes = false, number(optarg);
            break;
        default:
            fputs("usage: tail [-f] [-c number | -n number] [file]\n", stderr);
            return 1;
        }
    }
files:;
    if (argc - optind > 1) {
        fputs("usage: tail [-f] [-c number | -n number] [file]\n", stderr);
        return 1;
    }

    // Open the file; print the part asked for
    const char *name = argc > optind ? argv[optind] : "-";
    int fd = strcmp(name, "-") ? open(name, O_RDONLY) : STDIN_FILENO;
    if (fd < 0) {
        err(1, "%s", name);
    }
    if ((from_start ? skip_start(fd) : from_end(fd)) < 0) {
        err(1, "%s", name);
    }
    if (fflush(stdout)) {
        err(1, "stdout");
    }

    // -f: print what is appended, as it comes
    struct stat st;
    if (!follow || fstat(fd, &st) ||
        (fd == STDIN_FILENO && S_ISFIFO(st.st_mode))) {
        return 0; // a pipe to it is not followed, as POSIX has it
    }
    for (;;) { // what is appended, as it comes
        char buf[8192];
        ssize_t r = read(fd, buf, sizeof buf);
        if (r > 0) {
            out(buf, r);
            fflush(stdout);
            continue;
        }
        if (r < 0 && errno != EINTR) {
            err(1, "%s", name);
        }
        nanosleep(&(struct timespec){1, 0}, NULL);
    }
}
