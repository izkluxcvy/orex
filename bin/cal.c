#include <err.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *months[] = {"January",   "February", "March",    "April",
                               "May",       "June",     "July",     "August",
                               "September", "October",  "November", "December"};

static int leap(int y) {
    return y <= 1752 ? y % 4 == 0 : (y % 4 == 0 && y % 100) || y % 400 == 0;
}

static int days_in(int m, int y) {
    static const int d[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 1 && leap(y) ? 29 : d[m];
}

static int first_day(int m, int y) {
    long days = 0; // since 1 January of year 1, a Saturday in this reckoning
    for (int k = 1; k < y; k++) {
        days += leap(k) ? 366 : 365;
    }
    for (int k = 0; k < m; k++) {
        days += days_in(k, y);
    }
    if (y > 1752 || (y == 1752 && m > 8)) {
        days -= 11; // the days dropped in September 1752
    }
    return (days + 6) % 7;
}

static void month_rows(int m, int y, int with_year, char rows[8][32]) {
    // Print the title, centered, and the days of the week
    char title[32];
    if (with_year) {
        snprintf(title, sizeof title, "%s %d", months[m], y);
    } else {
        snprintf(title, sizeof title, "%s", months[m]);
    }
    int pad = (20 - (int)strlen(title)) / 2;
    snprintf(rows[0], 32, "%*s%s", pad, "", title);
    snprintf(rows[1], 32, "Su Mo Tu We Th Fr Sa");
    for (int r = 2; r < 8; r++) {
        rows[r][0] = 0;
    }

    // Lay out the days, a row a week
    int wd = first_day(m, y), n = days_in(m, y), r = 2;
    for (int d = 1, col = wd; d <= n; d++) {
        if (y == 1752 && m == 8 && d == 3) {
            d = 14; // 3-13 September 1752 never were
        }
        size_t len = strlen(rows[r]);
        snprintf(rows[r] + len, 32 - len, "%*d ", d == 1 ? 3 * col + 2 : 2,
                 d); // the 1st in its column
        if (++col == 7) {
            col = 0, r++;
        }
    }

    // Drop trailing blanks
    for (int k = 0; k < 8; k++) {
        size_t len = strlen(rows[k]);
        while (len && rows[k][len - 1] == ' ') {
            rows[k][--len] = 0;
        }
    }
}

static int number(const char *s, int lo, int hi, const char *what) {
    char *e;
    long v = strtol(s, &e, 10);
    if (*e || !*s || v < lo || v > hi) {
        errx(1, "%s: bad %s", s, what);
    }
    return v;
}

int main(int argc, char **argv) {
    // Read the operands; find today
    int i = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1;
    if (argc - i > 2) {
        fputs("usage: cal [[month] year]\n", stderr);
        return 1;
    }
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char rows[8][32];

    // A month
    if (argc - i != 1) {
        int m =
            argc - i == 2 ? number(argv[i], 1, 12, "month") - 1 : tm->tm_mon;
        int y = argc - i == 2 ? number(argv[i + 1], 1, 9999, "year")
                              : tm->tm_year + 1900;
        month_rows(m, y, 1, rows);
        for (int r = 0; r < 8; r++) {
            puts(rows[r]);
        }
        return fflush(stdout) ? 1 : 0;
    }

    // Else a year, three months to a row
    int y = number(argv[i], 1, 9999, "year");
    printf("%*s%d\n\n",
           (64 - (y > 999  ? 4
                  : y > 99 ? 3
                  : y > 9  ? 2
                           : 1)) /
               2,
           "", y);
    for (int q = 0; q < 4; q++) {
        char three[3][8][32];
        for (int k = 0; k < 3; k++) {
            month_rows(q * 3 + k, y, 0, three[k]);
        }
        for (int r = 0; r < 8; r++) {
            char line[80];
            snprintf(line, sizeof line, "%-20s  %-20s  %s", three[0][r],
                     three[1][r], three[2][r]);
            size_t len = strlen(line);
            while (len && line[len - 1] == ' ') {
                line[--len] = 0;
            }
            puts(line);
        }
    }
    return fflush(stdout) ? 1 : 0;
}
