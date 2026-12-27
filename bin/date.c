#include <ctype.h>
#include <err.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int two(const char *s) { return (s[0] - '0') * 10 + (s[1] - '0'); }

static int set_time(const char *s, int utc) {
    // Check for digits, 8, 10 or 12 of them
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++) {
        if (!isdigit((unsigned char)s[i])) {
            errx(1, "%s: bad date", s);
        }
    }
    if (n != 8 && n != 10 && n != 12) {
        errx(1, "%s: bad date", s);
    }

    // Start from now, with the fields given
    time_t now = time(NULL);
    struct tm tm = utc ? *gmtime(&now) : *localtime(&now);
    tm.tm_mon = two(s) - 1, tm.tm_mday = two(s + 2), tm.tm_hour = two(s + 4),
    tm.tm_min = two(s + 6);
    tm.tm_sec = 0;
    if (n == 12) {
        tm.tm_year = two(s + 8) * 100 + two(s + 10) - 1900;
    } else if (n == 10) {
        int yy = two(s + 8);
        tm.tm_year = yy < 69 ? yy + 100 : yy;
    }

    // Make it a time; refuse one that does not exist
    tm.tm_isdst = -1;
    struct tm want = tm;
    time_t t = utc ? timegm(&tm) : mktime(&tm);
    if (t == -1 || tm.tm_mday != want.tm_mday || tm.tm_mon != want.tm_mon ||
        tm.tm_hour != want.tm_hour || tm.tm_min != want.tm_min) {
        errx(1, "%s: bad date", s);
    }

    // Set the clock
    struct timespec ts = {t, 0};
    if (clock_settime(CLOCK_REALTIME, &ts)) {
        err(1, "clock_settime");
    }
    return 0;
}

int main(int argc, char **argv) {
    // Parse the options; -u is UTC
    setlocale(LC_ALL, "");
    int utc = 0, c;
    while ((c = getopt(argc, argv, "u")) != -1) {
        if (c != 'u') {
            fputs("usage: date [-u] [+format]\n       date [-u] "
                  "mmddhhmm[[cc]yy]\n",
                  stderr);
            return 1;
        }
        utc = 1;
    }
    if (utc) {
        setenv("TZ", "UTC0", 1);
        tzset();
    }

    // Take a +format, or the default
    if (argc - optind > 1) {
        fputs("usage: date [-u] [+format]\n       date [-u] mmddhhmm[[cc]yy]\n",
              stderr);
        return 1;
    }
    const char *fmt = "%a %b %e %H:%M:%S %Z %Y";
    if (argc > optind) {
        if (argv[optind][0] != '+') {
            return set_time(argv[optind], utc);
        }
        fmt = argv[optind] + 1;
    }

    // Format now
    time_t now = time(NULL);
    struct tm tm = *localtime(&now);
    size_t cap = 256;
    char *buf = NULL, *f;
    if (asprintf(&f, "%sx", fmt) <
        0) { // the x: a full buffer and an empty date look alike
        err(1, NULL);
    }
    size_t n = 0;
    for (; !n; cap *= 2) {
        buf = realloc(buf, cap);
        if (!buf) {
            err(1, NULL);
        }
        n = strftime(buf, cap, f, &tm);
    }
    buf[n - 1] = 0;
    puts(buf);
    return fflush(stdout) ? 1 : 0;
}
