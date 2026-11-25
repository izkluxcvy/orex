#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *const wday_names[] = {"Sunday",    "Monday",   "Tuesday",
                                         "Wednesday", "Thursday", "Friday",
                                         "Saturday"};
static const char *const mon_names[] = {
    "January", "February", "March",     "April",   "May",      "June",
    "July",    "August",   "September", "October", "November", "December"};

struct out {
    char *s;
    size_t max, n;
};

static void put(struct out *o, const char *p, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (o->n < o->max) {
            o->s[o->n] = p[i];
        }
        o->n++;
    }
}

static int leap(long y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }

static int iso_week(const struct tm *tm, long *iso_year) {
    long y = (long)tm->tm_year + 1900;
    int wd = (tm->tm_wday + 6) % 7; // 0: Mon
    int week = (tm->tm_yday - wd + 10) / 7;
    if (week < 1) {
        y--;
        int prev_days = 365 + leap(y);
        week = (tm->tm_yday + prev_days - wd + 10) / 7;
    } else if (week == 53) {
        int jan1 = (wd - tm->tm_yday % 7 + 7 * 60) % 7;
        if (!(jan1 == 3 || (jan1 == 2 && leap(y)))) {
            week = 1;
            y++;
        }
    }
    *iso_year = y;
    return week;
}

static void num(struct out *o, long v, int width, char pad, char flag,
                int plus_width) {
    char buf[32];
    int neg = v < 0;
    int n = snprintf(buf, sizeof(buf), "%ld", neg ? -v : v);
    char sign = neg ? '-' : 0;
    if (flag == '+' && !neg && (n > plus_width || width > plus_width)) {
        sign = '+';
    }
    if (flag == '-') {
        width = 0;
    } else if (flag == '_') {
        pad = ' ';
    } else if (flag == '0' || flag == '+') {
        pad = '0';
    }
    int len = n + (sign != 0);
    if (pad == ' ') {
        for (; len < width; len++) {
            put(o, " ", 1);
        }
    }
    if (sign) {
        put(o, &sign, 1);
    }
    if (pad == '0') {
        for (; len < width; len++) {
            put(o, "0", 1);
        }
    }
    put(o, buf, (size_t)n);
}

static void format(struct out *o, const char *f, const struct tm *tm);

static void convert(struct out *o, char c, char flag, int width,
                    const struct tm *tm) {
    long year = (long)tm->tm_year + 1900;
    long iso;
    int w = width;
    switch (c) {
    case 'a':
        put(o, wday_names[tm->tm_wday % 7], 3);
        break;
    case 'A':
        put(o, wday_names[tm->tm_wday % 7],
            strlen(wday_names[tm->tm_wday % 7]));
        break;
    case 'b':
    case 'h':
        put(o, mon_names[tm->tm_mon % 12], 3);
        break;
    case 'B':
        put(o, mon_names[tm->tm_mon % 12], strlen(mon_names[tm->tm_mon % 12]));
        break;
    case 'c':
        format(o, "%a %b %e %H:%M:%S %Y", tm);
        break;
    case 'C':
        num(o, year / 100 - (year < 0 && year % 100), w ? w : 2, '0', flag, 2);
    case 'd':
        num(o, tm->tm_mday, w ? w : 2, '0', flag, 2);
        break;
    case 'D':
        format(o, "%m/%d/%y", tm);
        break;
    case 'e':
        num(o, tm->tm_mday, w ? w : 2, ' ', flag, 2);
        break;
    case 'F': {
        char yf[16];
        struct out yo = {yf, sizeof(yf), 0};
        num(&yo, year, w > 6 ? w - 6 : 4, '0', flag ? flag : '+', 4);
        put(o, yf, yo.n);
        format(o, "-%m-%d", tm);
        break;
    }
    case 'g':
        iso_week(tm, &iso);
        num(o, (iso % 100 + 100) % 100, w ? w : 2, '0', flag, 2);
        break;
    case 'G':
        iso_week(tm, &iso);
        num(o, iso, w ? w : 4, '0', flag, 4);
        break;
    case 'H':
        num(o, tm->tm_hour, w ? w : 2, '0', flag, 2);
        break;
    case 'I':
        num(o, (tm->tm_hour + 11) % 12 + 1, w ? w : 2, '0', flag, 2);
        break;
    case 'j':
        num(o, tm->tm_yday + 1, w ? w : 3, '0', flag, 3);
        break;
    case 'm':
        num(o, tm->tm_mon + 1, w ? w : 2, '0', flag, 2);
        break;
    case 'M':
        num(o, tm->tm_min, w ? w : 2, '0', flag, 2);
        break;
    case 'n':
        put(o, "\n", 1);
        break;
    case 'p':
        put(o, tm->tm_hour < 12 ? "AM" : "PM", 2);
        break;
    case 'r':
        format(o, "%I:%M:%S %p", tm);
        break;
    case 'R':
        format(o, "%H:%M", tm);
        break;
    case 's': {
        struct tm copy = *tm;
        num(o, (long)mktime(&copy), w, '0', flag, 1);
        break;
    }
    case 'S':
        num(o, tm->tm_sec, w ? w : 2, '0', flag, 2);
        break;
    case 't':
        put(o, "\t", 1);
        break;
    case 'T':
        format(o, "%H:%M:%S", tm);
        break;
    case 'u':
        num(o, tm->tm_wday ? tm->tm_wday : 7, w ? w : 1, '0', flag, 1);
        break;
    case 'U':
        num(o, (tm->tm_yday + 7 - tm->tm_wday) / 7, w ? w : 2, '0', flag, 2);
        break;
    case 'V':
        num(o, iso_week(tm, &iso), w ? w : 2, '0', flag, 2);
        break;
    case 'w':
        num(o, tm->tm_wday, w ? w : 1, '0', flag, 1);
        break;
    case 'W':
        num(o, (tm->tm_yday + 7 - (tm->tm_wday + 6) % 7) / 7, w ? w : 2, '0',
            flag, 2);
        break;
    case 'x':
        format(o, "%m/%d/%y", tm);
        break;
    case 'X':
        format(o, "%H:%M:%S", tm);
        break;
    case 'y':
        num(o, (year % 100 + 100) % 100, w ? w : 2, '0', flag, 2);
        break;
    case 'Y':
        num(o, year, w, '0', flag, 4);
        break;
    case 'z': {
        long off = tm->tm_gmtoff;
        char sign = off < 0 ? '-' : '+';
        off = off < 0 ? -off : off;
        put(o, &sign, 1);
        num(o, off / 3600 * 100 + off / 60 % 60, 4, '0', 0, 4);
        break;
    }
    case 'Z': {
        const char *z = tm->tm_zone        ? tm->tm_zone
                        : tm->tm_isdst > 0 ? tzname[1]
                                           : tzname[0];
        put(o, z, strlen(z));
        break;
    }
    case '%':
        put(o, "%", 1);
        break;
    default:
        put(o, "%", 1);
        put(o, &c, 1);
    }
}

static void format(struct out *o, const char *f, const struct tm *tm) {
    for (; *f; f++) {
        if (*f != '%') {
            put(o, f, 1);
            continue;
        }

        char flag = 0;
        if (strchr("_-0^#+", f[1])) {
            flag = *++f;
        }
        int width = 0;
        while (f[1] >= '0' && f[1] <= '9') {
            width = width < 1000 ? width * 10 + (*++f - '0') : width;
        }
        if (f[1] == 'E' || f[1] == 'O') {
            f++;
        }
        if (!f[1]) {
            put(o, "%", 1);
            break;
        }
        convert(o, *++f, flag == '^' || flag == '#' ? 0 : flag, width, tm);
    }
}

size_t strftime(char *__restrict s, size_t max, const char *__restrict fmt,
                const struct tm *__restrict tm) {
    struct out o = {s, max, 0};
    format(&o, fmt, tm);
    if (o.n >= max) {
        return 0;
    }
    s[o.n] = '\0';
    return o.n;
}

size_t strftime_l(char *__restrict s, size_t max, const char *__restrict fmt,
                  const struct tm *__restrict tm, locale_t loc) {
    (void)loc;
    return strftime(s, max, fmt, tm);
}
