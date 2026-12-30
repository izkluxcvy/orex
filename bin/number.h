#pragma once
#include <err.h>
#include <errno.h>
#include <stdlib.h>

// The decimal number in text, from min to max. *why: NULL, or what is wrong,
// and the result is 0.
static long long parse_number(const char *text, long long min, long long max,
                              const char **why) {
    char *end;
    errno = 0;
    long long value = strtoll(text, &end, 10);
    if (end == text || *end) {
        *why = "invalid";
    } else if (value < min || (errno == ERANGE && value < 0)) {
        *why = "too small";
    } else if (value > max || errno == ERANGE) {
        *why = "too large";
    } else {
        *why = nullptr;
        return value;
    }
    return 0;
}

// The number that an option's argument is. If it is not one, end, saying that
// it is a bad what.
static inline long long parse_argument(const char *text, long long min,
                                       long long max, const char *what) {
    const char *why;
    long long value = parse_number(text, min, max, &why);
    if (why) {
        errx(1, "%s: bad %s", text, what);
    }
    return value;
}
