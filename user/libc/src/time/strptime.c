#include <ctype.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static const char *const wday_names[] = {"Sunday",    "Monday",   "Tuesday",
                                         "Wednesday", "Thursday", "Friday",
                                         "Saturday"};
static const char *const mon_names[] = {
    "January", "February", "March",     "April",   "May",      "June",
    "July",    "August",   "September", "October", "November", "December"};

static const char *number(const char *s, int digits, int lo, int hi, int *out) {
    while (isspace((unsigned char)*s)) {
        s++;
    }
    int neg = 0;
    if ((*s == '+' || *s == '-') && lo < 0) {
        neg = *s++ == '-';
    }
    if (!isdigit((unsigned char)*s)) {
        return nullptr;
    }
    long v = 0;
    for (int i = 0; i < digits && isdigit((unsigned char)*s); i++) {
        v = v * 10 + (*s++ - '0');
    }
    v = neg ? -v : v;
    if (v < lo || v > hi) {
        return nullptr;
    }
    *out = (int)v;
    return s;
}

static const char *name(const char *s, const char *const *names, int n,
                        int *out) {
    for (int i = 0; i < n; i++) {
        size_t len = strlen(names[i]);
        if (!strncasecmp(s, names[i], len)) {
            *out = i;
            return s + len;
        }
        if (!strncasecmp(s, names[i], 3)) {
            *out = i;
            return s + 3;
        }
    }
    return nullptr;
}

static int leap(long y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }

struct state {
    int century, year2, have_year, have_mon, have_mday, have_yday, pm, hour12;
};

static const char *parse(const char *s, const char *f, struct tm *tm,
                         struct state *st) {
    int v;
    for (; s && *f; f++) {
        if (isspace((unsigned char)*f)) {
            while (isspace((unsigned char)*s)) {
                s++;
            }
            continue;
        }
        if (*f != '%') {
            if (*s++ != *f) {
                return nullptr;
            }
            continue;
        }
        f++;
        if (*f == 'E' || *f == 'O') {
            f++;
        }

        switch (*f) {
        case 'a':
        case 'A':
            s = name(s, wday_names, 7, &tm->tm_wday);
            break;
        case 'b':
        case 'B':
        case 'h':
            s = name(s, mon_names, 12, &tm->tm_mon);
            st->have_mon = 1;
            break;
        case 'c':
            s = parse(s, "%a %b %e %H:%M:%S %Y", tm, st);
            break;
        case 'C':
            s = number(s, 2, 0, 99, &st->century);
        case 'd':
        case 'e':
            s = number(s, 2, 1, 31, &tm->tm_mday);
            st->have_mday = 1;
            break;
        case 'D':
        case 'x':
            s = parse(s, "%m/%d/%y", tm, st);
            break;
        case 'H':
            s = number(s, 2, 0, 23, &tm->tm_hour);
            st->hour12 = 0;
            break;
        case 'I':
            s = number(s, 2, 1, 12, &tm->tm_hour);
            st->hour12 = 1;
            break;
        case 'j':
            if ((s = number(s, 3, 1, 366, &v))) {
                tm->tm_yday = v - 1;
                st->have_yday = 1;
            }
            break;
        case 'm':
            if ((s = number(s, 2, 1, 12, &v))) {
                tm->tm_mon = v - 1;
                st->have_mon = 1;
            }
            break;
        case 'M':
            s = number(s, 2, 0, 59, &tm->tm_min);
            break;
        case 'n':
        case 't':
            while (isspace((unsigned char)*s)) {
                s++;
            }
            break;
        case 'p':
            while (isspace((unsigned char)*s)) {
                s++;
            }
            if (!strncasecmp(s, "AM", 2) || !strncasecmp(s, "PM", 2)) {
                st->pm = toupper((unsigned char)*s) == 'P' ? 1 : 0;
                s += 2;
            } else {
                s = nullptr;
            }
            break;
        case 'r':
            s = parse(s, "%I:%M:%S %p", tm, st);
            break;
        case 'R':
            s = parse(s, "%H:%M", tm, st);
            break;
        case 'S':
            s = number(s, 2, 0, 60, &tm->tm_sec);
            break;
        case 'T':
        case 'X':
            s = parse(s, "%H:%M:%S", tm, st);
            break;
        case 'u':
            if ((s = number(s, 1, 1, 7, &v))) {
                tm->tm_wday = v % 7;
            }
            break;
        case 'w':
            s = number(s, 1, 0, 6, &tm->tm_wday);
            break;
        case 'U':
        case 'W':
        case 'V':
            s = number(s, 2, 0, 53, &v);
            break;
        case 'y':
            if ((s = number(s, 2, 0, 99, &st->year2))) {
                st->have_year = 2;
            }
            break;
        case 'Y':
            if ((s = number(s, 4, -9999, 9999, &v))) {
                tm->tm_year = v - 1900;
                st->have_year = 1;
            }
            break;
        case 'z': {
            while (isspace((unsigned char)*s)) {
                s++;
            }
            if (*s == 'Z') {
                tm->tm_gmtoff = 0;
                s++;
                break;
            }
            int sign = *s == '-' ? -1 : *s == '+' ? 1 : 0;
            int hh, mm = 0;
            if (!sign || !(s = number(s + 1, 2, 0, 24, &hh))) {
                return nullptr;
            }
            if (*s == ':') {
                s++;
            }
            if (isdigit((unsigned char)*s) && !(s = number(s, 2, 0, 59, &mm))) {
                return nullptr;
            }
            tm->tm_gmtoff = sign * (hh * 3600L + mm * 60);
            break;
        }
        case '%':
            s = *s == '%' ? s + 1 : nullptr;
            break;
        default:
            return nullptr;
        }
    }
    return s;
}

char *strptime(const char *__restrict s, const char *__restrict fmt,
               struct tm *__restrict tm) {
    struct state st = {.century = -1};
    const char *end = parse(s, fmt, tm, &st);
    if (!end) {
        return nullptr;
    }
    if (st.hour12) {
        tm->tm_hour = tm->tm_hour % 12 + (st.pm > 0 ? 12 : 0);
    } else if (st.pm > 0 && tm->tm_hour < 12) {
        tm->tm_hour += 12;
    }
    if (st.have_year == 2) {
        int c = st.century >= 0 ? st.century : st.year2 < 69 ? 20 : 19;
        tm->tm_year = c * 100 + st.year2 - 1900;
    } else if (st.century >= 0 && !st.have_year) {
        tm->tm_year = st.century * 100 - 1900;
    }
    int y = tm->tm_year + 1900;
    if (st.have_yday && !st.have_mon && !st.have_year) {
        static const int cum[] = {0,   31,  59,  90,  120, 151, 181,
                                  212, 243, 273, 304, 334, 365};
        int m = 0;
        while (m < 11 && tm->tm_yday >= cum[m + 1] + (m + 1 >= 2 && leap(y))) {
            m++;
        }
        tm->tm_mon = m;
        tm->tm_mday = tm->tm_yday - cum[m] - (m >= 2 && leap(y)) + 1;
        st.have_mon = st.have_mday = 1;
    }
    if (st.have_mon && st.have_mday && st.have_year) {
        struct tm t = {.tm_year = tm->tm_year,
                       .tm_mon = tm->tm_mon,
                       .tm_mday = tm->tm_mday,
                       .tm_hour = 12};
        timegm(&t);
        tm->tm_wday = t.tm_wday;
        tm->tm_yday = t.tm_yday;
    }
    return (char *)end;
}
