#include <ctype.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int two(const char *s) { return (s[0] - '0') * 10 + (s[1] - '0'); }

// [[CC]YY]MMDDhhmm[.SS], local time.
static struct timespec parse_t(const char *s) {
    // Check for digits, and a right length
    size_t n = strlen(s);
    const char *dot = strchr(s, '.');
    size_t len = dot ? (size_t)(dot - s) : n;
    for (size_t i = 0; i < n; i++) {
        if (!isdigit((unsigned char)s[i]) && s + i != dot) {
            errx(1, "%s: bad time", s);
        }
    }
    if ((len != 8 && len != 10 && len != 12) || (dot && strlen(dot) != 3)) {
        errx(1, "%s: bad time", s);
    }

    // Put the fields in a struct tm
    time_t now = time(NULL);
    struct tm tm = *localtime(&now);
    const char *p = s;
    if (len == 12) {
        tm.tm_year = two(p) * 100 + two(p + 2) - 1900, p += 4;
    } else if (len == 10) {
        int yy = two(p);
        tm.tm_year = yy < 69 ? yy + 100 : yy,
        p += 2; // 69-99: 19yy, 00-68: 20yy
    }
    tm.tm_mon = two(p) - 1, tm.tm_mday = two(p + 2), tm.tm_hour = two(p + 4),
    tm.tm_min = two(p + 6);
    tm.tm_sec = dot ? two(dot + 1) : 0;
    tm.tm_isdst = -1;

    // Make it a time; refuse one that does not exist
    struct tm want = tm;
    time_t t = mktime(&tm);
    if (t == -1 || tm.tm_mon != want.tm_mon || tm.tm_mday != want.tm_mday ||
        tm.tm_hour != want.tm_hour) {
        errx(1, "%s: bad time", s);
    }
    return (struct timespec){t, 0};
}

// YYYY-MM-DDThh:mm:SS[.frac][Z], T or a space; Z for UTC.
static struct timespec parse_d(const char *s) {
    // Read YYYY-MM-DDThh:mm:ss
    struct tm tm = {0};
    char sep = 0;
    int used = 0;
    if (sscanf(s, "%4d-%2d-%2d%c%2d:%2d:%2d%n", &tm.tm_year, &tm.tm_mon,
               &tm.tm_mday, &sep, &tm.tm_hour, &tm.tm_min, &tm.tm_sec,
               &used) != 7 ||
        (sep != 'T' && sep != ' ')) {
        errx(1, "%s: bad date", s);
    }
    tm.tm_year -= 1900, tm.tm_mon--;

    // Read a fraction of a second
    const char *p = s + used;
    long nsec = 0;
    if (*p == '.' || *p == ',') {
        long scale = 100000000;
        for (p++; isdigit((unsigned char)*p); p++, scale /= 10) {
            nsec += (*p - '0') * scale;
        }
    }

    // Z: UTC; otherwise local time
    time_t t;
    if (*p == 'Z' && !p[1]) {
        t = timegm(&tm);
    } else if (!*p) {
        tm.tm_isdst = -1;
        t = mktime(&tm);
    } else {
        errx(1, "%s: bad date", s);
    }
    return (struct timespec){t, nsec};
}

int main(int argc, char **argv) {
    // Parse the options
    int a = 0, m = 0, nocreate = 0, c, given = 0;
    struct timespec ts[2] = {{0, UTIME_NOW}, {0, UTIME_NOW}};
    while ((c = getopt(argc, argv, "acmr:t:d:")) != -1) {
        switch (c) {
        case 'a':
            a = 1;
            break;
        case 'c':
            nocreate = 1;
            break;
        case 'm':
            m = 1;
            break;
        case 'r': {
            struct stat st;
            if (stat(optarg, &st)) {
                err(1, "%s", optarg);
            }
            ts[0] = st.st_atim, ts[1] = st.st_mtim, given++;
            break;
        }
        case 't':
            ts[0] = ts[1] = parse_t(optarg), given++;
            break;
        case 'd':
            ts[0] = ts[1] = parse_d(optarg), given++;
            break;
        default:
            goto usage;
        }
    }
    if (optind == argc || given > 1) {
    usage:
        fputs("usage: touch [-acm] [-r ref_file | -t time | -d date_time] "
              "file...\n",
              stderr);
        return 1;
    }

    // Choose which times
    if (a && !m) {
        ts[1].tv_nsec = UTIME_OMIT;
    } else if (m && !a) {
        ts[0].tv_nsec = UTIME_OMIT;
    }

    // Touch each file
    int status = 0;
    for (int i = optind; i < argc; i++) {
        if (utimensat(AT_FDCWD, argv[i], ts, 0) == 0) {
            continue;
        }
        if (errno != ENOENT || nocreate) {
            if (errno != ENOENT) {
                warn("%s", argv[i]);
                status = 1;
            }
            continue;
        }
        int fd = open(argv[i], O_WRONLY | O_CREAT, 0666);
        if (fd < 0 || futimens(fd, ts)) {
            warn("%s", argv[i]);
            status = 1;
        }
        if (fd >= 0) {
            close(fd);
        }
    }
    return status;
}
