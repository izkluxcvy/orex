#include <err.h>
#include <errno.h>
#include <regex.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *prefix = "xx";
static int keep, silent, digits = 2;
static char **lines;
static size_t nlines;
static int nfiles;

static void remove_all(void) {
    for (int i = 0; i < nfiles; i++) {
        char name[4096];
        snprintf(name, sizeof name, "%s%0*d", prefix, digits, i);
        unlink(name);
    }
}

[[noreturn]] static void fail(const char *msg, const char *arg) {
    warnx("%s: %s", arg, msg);
    if (!keep) {
        remove_all();
    }
    exit(1);
}

static void onsig(int sig) {
    (void)sig;
    if (!keep) {
        remove_all();
    }
    _exit(1);
}

static void emit(size_t from, size_t to) {
    // Open the next file
    char name[4096];
    if (snprintf(name, sizeof name, "%s%0*d", prefix, digits, nfiles) >=
        (int)sizeof name) {
        fail(strerror(ENAMETOOLONG), prefix);
    }
    FILE *f = fopen(name, "w");
    if (!f) {
        fail(strerror(errno), name);
    }
    nfiles++;

    // Write the lines, counting the bytes
    long long size = 0;
    for (size_t i = from; i < to; i++) {
        size += strlen(lines[i]);
        fputs(lines[i], f);
    }

    // Close it; print the size
    if (ferror(f) | fclose(f)) {
        fail(strerror(errno), name);
    }
    if (!silent) {
        printf("%lld\n", size);
    }
}

static size_t find(const char *pat, size_t i, const char *arg) {
    regex_t re;
    if (regcomp(&re, pat, REG_NOSUB)) {
        fail("bad expression", arg);
    }
    for (int hit = 0; i < nlines; i++) {
        // Hide the newline: $ is before it
        size_t len = strlen(lines[i]);
        int nl = lines[i][len - 1] == '\n';
        if (nl) {
            lines[i][len - 1] = 0;
        }
        hit = !regexec(&re, lines[i], 0, NULL, 0);
        if (nl) {
            lines[i][len - 1] = '\n';
        }
        if (hit) {
            break;
        }
    }
    regfree(&re);
    return i;
}

int main(int argc, char **argv) {
    // Parse the options
    int c;
    while ((c = getopt(argc, argv, "ksf:n:")) != -1) {
        switch (c) {
        case 'k':
            keep = 1;
            break;
        case 's':
            silent = 1;
            break;
        case 'f':
            prefix = optarg;
            break;
        case 'n':
            digits = atoi(optarg);
            if (digits < 1 || digits > 20) {
                errx(1, "%s: bad number", optarg);
            }
            break;
        default:
            goto usage;
        }
    }
    if (argc - optind < 2) {
    usage:
        fputs("usage: csplit [-ks] [-f prefix] [-n number] file arg...\n",
              stderr);
        return 1;
    }

    // Read all the lines into memory
    FILE *in = strcmp(argv[optind], "-") ? fopen(argv[optind], "r") : stdin;
    if (!in) {
        err(1, "%s", argv[optind]);
    }
    char *line = NULL;
    size_t cap = 0, lcap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, in)) > 0) {
        if (nlines == lcap) {
            lines =
                realloc(lines, (lcap = lcap ? 2 * lcap : 1024) * sizeof *lines);
        }
        if (!lines || !(lines[nlines++] = strdup(line))) {
            err(1, NULL);
        }
    }
    if (ferror(in)) {
        err(1, "%s", argv[optind]);
    }

    // Write a piece for each pattern or line number
    signal(SIGHUP, onsig), signal(SIGINT, onsig), signal(SIGTERM, onsig);
    long pos = 0; // the first line not yet written
    long from =
        0; // where the next search starts: past the line the last one found
    for (int a = optind + 1; a < argc; a++) {
        // A {num} or {*} after the operand
        const char *arg = argv[a];
        long reps = 0;
        int forever = 0, rep = a + 1 < argc && argv[a + 1][0] == '{';
        if (rep) {
            char *e;
            if (!strcmp(argv[a + 1], "{*}")) {
                forever = 1;
            } else {
                reps = strtol(argv[a + 1] + 1, &e, 10);
                if (*e != '}' || e[1] || reps < 0) {
                    fail("bad repetition", argv[a + 1]);
                }
            }
        }

        // /re/[offset] writes, %re%[offset] skips; or a line number
        char d = arg[0], *e;
        char *pat = NULL;
        long num; // the offset, or the line
        if (d == '/' || d == '%') {
            const char *end = strrchr(arg, d);
            pat = strndup(arg + 1, end - arg - (end > arg));
            num = strtol(end + 1, &e, 10);
            if (end == arg || !pat || *e) {
                fail("bad expression", arg);
            }
        } else {
            num = strtol(arg, &e, 10);
            if (*e || num < 1) {
                fail("bad line number", arg);
            }
        }

        for (long r = 0; r <= reps || forever; r++) {
            // Find where to cut
            long target;
            if (pat) {
                long found = find(pat, from > pos ? from : pos, arg);
                if (found == (long)nlines) {
                    if (forever) {
                        goto done;
                    }
                    fail("no match", arg);
                }
                target = found + num;
                from = found + 1;
            } else {
                target = num - 1 + r * num; // line num, then every num lines on
            }
            if (target >= (long)nlines && forever) {
                goto done;
            }
            if (target < pos || target >= (long)nlines) {
                fail("out of range", arg);
            }

            // Write what is before it, or skip it
            if (d != '%') {
                emit(pos, target);
            }
            pos = target;
        }
        free(pat);
        if (rep) { // {0} too, which repeats nothing
            a++;
        }
    }
done:
    // Write the rest
    emit(pos, nlines);
    return fflush(stdout) ? 1 : 0;
}
