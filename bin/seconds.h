#pragma once
#include <stdlib.h>
#include <time.h>

// Read a time in seconds, which may have a fraction. *end is what follows it.
// Returns -1 if it is not a time.
static inline double parse_seconds(const char *text, char **end) {
    double seconds = strtod(text, end);
    bool is_time = *end != text && seconds >= 0; // NaN is not
    return is_time ? seconds : -1;
}

static inline struct timespec make_timespec(double seconds) {
    constexpr double max_seconds = 1e15; // that a time_t holds, and long enough
    if (seconds > max_seconds) {
        seconds = max_seconds;
    }
    time_t whole = (time_t)seconds;
    return (struct timespec){
        .tv_sec = whole, .tv_nsec = (long)((seconds - (double)whole) * 1e9)};
}
