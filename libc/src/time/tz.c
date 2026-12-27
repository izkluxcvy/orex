#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/*
 * calendar
 */

static int64_t days_from_civil(int64_t y, int m, int d) {
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *y, int *m, int *d) {
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

static int leap(int64_t y) {
    return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
}

static int64_t floordiv(int64_t a, int64_t b) {
    return a / b - (a % b != 0 && (a < 0) != (b < 0));
}

struct tm *gmtime_r(const time_t *__restrict t, struct tm *__restrict tm) {
    int64_t days = floordiv(*t, 86400);
    int64_t secs = *t - days * 86400;
    int64_t y;
    int m, d;
    civil_from_days(days, &y, &m, &d);
    if (y - 1900 > INT_MAX || y - 1900 < INT_MIN) {
        errno = EOVERFLOW;
        return nullptr;
    }
    *tm = (struct tm){.tm_sec = (int)(secs % 60),
                      .tm_min = (int)((secs / 60) % 60),
                      .tm_hour = (int)(secs / 3600),
                      .tm_mday = d,
                      .tm_mon = m - 1,
                      .tm_year = (int)(y - 1900),
                      .tm_wday = (int)((days % 7 + 11) % 7),
                      .tm_yday = (int)(days - days_from_civil(y, 1, 1)),
                      .tm_isdst = 0,
                      .tm_gmtoff = 0,
                      .tm_zone = "GMT"};
    return tm;
}

struct tm *gmtime(const time_t *t) {
    static struct tm tm;
    return gmtime_r(t, &tm);
}

static int64_t fields_to_secs(const struct tm *tm) {
    int64_t mon = tm->tm_mon;
    int64_t year = (int64_t)tm->tm_year + 1900 + floordiv(mon, 12);
    mon -= floordiv(mon, 12) * 12;
    int64_t days = days_from_civil(year, (int)mon + 1, 1) + tm->tm_mday - 1;
    return days * 86400 + (int64_t)tm->tm_hour * 3600 +
           (int64_t)tm->tm_min * 60 + tm->tm_sec;
}

time_t timegm(struct tm *tm) {
    time_t t = fields_to_secs(tm);
    if (!gmtime_r(&t, tm)) {
        return -1;
    }
    return t;
}

/*
 * timezone
 */

struct rule {
    char kind; // J: 1-365 without leap, D: 0-365, M: month.week.day
    int a, b, c;
    long time;
};

static struct {
    char std[16], dst[16];
    long std_off, dst_off;
    int has_dst;
    struct rule start, end;
} zone;

char *tzname[2] = {"UTC", "UTC"};
long timezone;
int daylight;

static char parsed[256];
static int zone_set;

static const char *name(const char *s, char *out) {
    size_t n = 0;
    if (*s == '<') {
        for (s++; *s && *s != '>'; s++) {
            if (!isalnum((unsigned char)*s) && *s != '+' && *s != '-') {
                return nullptr;
            }
            if (n < 15) {
                out[n++] = *s;
            }
        }
        if (*s++ != '>') {
            return nullptr;
        }
    } else {
        for (; isalpha((unsigned char)*s); s++) {
            if (n < 15) {
                out[n++] = *s;
            }
        }
    }
    out[n] = '\0';
    return n >= 3 ? s : nullptr;
}

static const char *hms(const char *s, long *out, int max_hours) {
    int sign = 1;
    if (*s == '+' || *s == '-') {
        sign = *s++ == '-' ? -1 : 1;
    }
    if (!isdigit((unsigned char)*s)) {
        return nullptr;
    }
    long v[3] = {0, 0, 0};
    for (int i = 0; i < 3; i++) {
        if (i && *s != ':') {
            break;
        }
        s += i != 0;
        if (!isdigit((unsigned char)*s)) {
            return nullptr;
        }
        while (isdigit((unsigned char)*s)) {
            v[i] = v[i] * 10 + (*s++ - '0');
        }
    }
    if (v[0] > max_hours || v[1] > 59 || v[2] > 59) {
        return nullptr;
    }
    *out = sign * (v[0] * 3600 + v[1] * 60 + v[2]);
    return s;
}

static const char *number(const char *s, int *out) {
    if (!isdigit((unsigned char)*s)) {
        return nullptr;
    }
    int n = 0;
    while (isdigit((unsigned char)*s)) {
        n = n * 10 + (*s++ - '0');
    }
    *out = n;
    return s;
}

static const char *rule(const char *s, struct rule *r) {
    *r = (struct rule){.time = 7200};
    if (*s == 'M') {
        r->kind = 'M';
        if (!(s = number(s + 1, &r->a)) || *s++ != '.' ||
            !(s = number(s, &r->b)) || *s++ != '.' || !(s = number(s, &r->c)) ||
            r->a < 1 || r->a > 12 || r->b < 1 || r->b > 5 || r->c > 6) {
            return nullptr;
        }
    } else if (*s == 'J') {
        r->kind = 'J';
        if (!(s = number(s + 1, &r->a)) || r->a < 1 || r->a > 365) {
            return nullptr;
        }
    } else {
        r->kind = 'D';
        if (!(s = number(s, &r->a)) || r->a > 365) {
            return nullptr;
        }
    }
    if (*s == '/') {
        s = hms(s + 1, &r->time, 167);
    }
    return s;
}

static int parse(const char *s) {
    long off;
    if (!(s = name(s, zone.std)) || !(s = hms(s, &off, 24))) {
        return -1;
    }
    zone.std_off = -off;
    zone.has_dst = 0;
    // no dst
    if (!*s) {
        return 0;
    }

    // dst
    if (!(s = name(s, zone.dst))) {
        return -1;
    }
    zone.has_dst = 1;
    zone.dst_off = zone.std_off + 3600;
    if (*s && *s != ',') {
        if (!(s = hms(s, &off, 24))) {
            return -1;
        }
        zone.dst_off = -off;
    }
    const char *rules = *s ? s : ",M3.2.0,M11.1.0";
    if (*rules++ != ',' || !(rules = rule(rules, &zone.start)) ||
        *rules++ != ',' || !(rules = rule(rules, &zone.end)) || *rules) {
        return -1;
    }
    return 0;
}

void tzset() {
    const char *tz = getenv("TZ");
    if (!tz || !*tz || *tz == ':') {
        tz = "UTC0";
    }
    if (zone_set && !strcmp(tz, parsed)) {
        return;
    }
    snprintf(parsed, sizeof(parsed), "%s", tz);
    zone_set = 1;
    if (parse(tz) != 0) {
        parse("UTC0");
    }
    tzname[0] = zone.std;
    tzname[1] = zone.has_dst ? zone.dst : zone.std;
    timezone = -zone.std_off;
    daylight = zone.has_dst;
}

static int64_t transition(const struct rule *r, int64_t y, long off) {
    int64_t yday;
    if (r->kind == 'J') {
        yday = r->a - 1 + (leap(y) && r->a >= 60);
    } else if (r->kind == 'D') {
        yday = r->a;
    } else {
        static const int mdays[] = {31, 28, 31, 30, 31, 30,
                                    31, 31, 30, 31, 30, 31};
        int64_t first = days_from_civil(y, r->a, 1);
        int wday1 = (int)((first % 7 + 11) % 7);
        int day = 1 + (r->c - wday1 + 7) % 7 + (r->b - 1) * 7;
        int len = mdays[r->a - 1] + (r->a == 2 && leap(y));
        while (day > len) {
            day -= 7;
        }
        yday = first + day - 1 - days_from_civil(y, 1, 1);
    }
    return (days_from_civil(y, 1, 1) + yday) * 86400 + r->time - off;
}

static int in_dst(time_t t) {
    if (!zone.has_dst) {
        return 0;
    }
    int64_t y;
    int m, d;
    civil_from_days(floordiv(t + zone.std_off, 86400), &y, &m, &d);
    int64_t start = transition(&zone.start, y, zone.std_off);
    int64_t end = transition(&zone.end, y, zone.dst_off);
    if (start < end) {
        return t >= start && t < end;
    } else {
        return !(t >= end && t < start);
    }
}

struct tm *localtime_r(const time_t *__restrict t, struct tm *__restrict tm) {
    tzset();
    int dst = in_dst(*t);
    long off = dst ? zone.dst_off : zone.std_off;
    time_t l = *t + off;
    if (!gmtime_r(&l, tm)) {
        return nullptr;
    }
    tm->tm_isdst = dst;
    tm->tm_gmtoff = off;
    tm->tm_zone = dst ? zone.dst : zone.std;
    return tm;
}

struct tm *localtime(const time_t *t) {
    static struct tm tm;
    return localtime_r(t, &tm);
}

time_t mktime(struct tm *tm) {
    tzset();
    int64_t local = fields_to_secs(tm);
    time_t t = local - zone.std_off;
    if (zone.has_dst) {
        time_t as_dst = local - zone.dst_off;
        time_t as_std = t;
        if (tm->tm_isdst > 0) {
            t = as_dst;
        } else if (tm->tm_isdst < 0) {
            t = in_dst(as_dst) ? as_dst : as_std;
        }
    }
    struct tm out;
    if (!localtime_r(&t, &out)) {
        return -1;
    }
    *tm = out;
    return t;
}

/*
 * format
 */

static const char wdays[] = "SunMonTueWedThuFriSat";
static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";

char *asctime_r(const struct tm *__restrict tm, char *__restrict buf) {
    if (tm->tm_wday < 0 || tm->tm_wday > 6 || tm->tm_mon < 0 ||
        tm->tm_mon > 11) {
        errno = EINVAL;
        return nullptr;
    }
    int n =
        snprintf(buf, 26, "%.3s %.3s%3d %.2d:%.2d:%.2d %d\n",
                 wdays + 3 * tm->tm_wday, months + 3 * tm->tm_mon, tm->tm_mday,
                 tm->tm_hour, tm->tm_min, tm->tm_sec, 1900 + tm->tm_year);
    if (n >= 26) {
        errno = EOVERFLOW;
        return nullptr;
    }
    return buf;
}

char *asctime(const struct tm *tm) {
    static char buf[26];
    return asctime_r(tm, buf);
}

char *ctime_r(const time_t *t, char *buf) {
    struct tm tm;
    return localtime_r(t, &tm) ? asctime_r(&tm, buf) : nullptr;
}

char *ctime(const time_t *t) {
    static char buf[26];
    return ctime_r(t, buf);
}
