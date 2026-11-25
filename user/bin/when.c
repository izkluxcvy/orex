#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void show(const char *tz, time_t t) {
    char buf[64];
    struct tm tm;
    setenv("TZ", tz, 1);
    localtime_r(&t, &tm);
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S %Z (%z)", &tm);
    printf("  %-28s %s\n", tz, buf);
}

int main() {
    time_t now = time(nullptr);
    printf("%lld seconds since the epoch, which is\n", (long long)now);
    show("UTC0", now);
    show("JST-9", now);
    show("EST5EDT,M3.2.0,M11.1.0", now);

    struct tm spring = {.tm_year = 126,
                        .tm_mon = 2,
                        .tm_mday = 8,
                        .tm_hour = 6,
                        .tm_min = 59,
                        .tm_sec = 59};
    time_t t = timegm(&spring);
    printf("a spring night in New York:\n");
    show("EST5EDT,M3.2.0,M11.1.0", t);
    show("EST5EDT,M3.2.0,M11.1.0", t + 1);

    setenv("TZ", "UTC0", 1);
    struct tm odd = {.tm_year = 124, .tm_mon = 0, .tm_mday = 32 + 29};
    mktime(&odd);
    char buf[64];
    strftime(buf, sizeof(buf), "%A %F, day %j, ISO week %G-W%V-%u", &odd);
    printf("2024-01-61 is %s\n", buf);

    struct tm in = {0};
    const char *rest =
        strptime("Tue, 1 Oct 2026 12:34:56", "%a, %d %b %Y %T", &in);
    strftime(buf, sizeof(buf), "%c", &in);
    printf("strptime: %s (%s left)\n", buf,
           rest && !*rest ? "nothing" : "something");
    return 0;
}
