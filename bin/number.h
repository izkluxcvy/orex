#pragma once
#include <errno.h>
#include <stdlib.h>

static long long parse_num(const char *s, long long min, long long max,
                           const char **why) {
    char *end;
    errno = 0;
    long long v = strtoll(s, &end, 10);
    if (end == s || *end) {
        *why = "invalid";
    } else if (v < min || (errno == ERANGE && v < 0)) {
        *why = "too small";
    } else if (v > max || errno == ERANGE) {
        *why = "too large";
    } else {
        *why = NULL;
        return v;
    }
    return 0;
}
