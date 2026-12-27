#pragma once
#include <stdio.h>

static int size_text(char *s, size_t size, unsigned long long v, int human) {
    if (!human || v < 1024) {
        return snprintf(s, size, "%llu", v);
    }

    // Find the unit that leaves less than 1024
    const char *name = "KMGTPE";
    unsigned long long unit = 1024;
    while ((v + unit - 1) / unit >= 1024) {
        unit *= 1024, name++;
    }

    // Below 10, show tenths
    unsigned long long tenths =
        v / unit * 10 + (v % unit * 10 + unit - 1) / unit;
    if (tenths < 100) {
        return snprintf(s, size, "%llu.%llu%c", tenths / 10, tenths % 10,
                        *name);
    }
    return snprintf(s, size, "%llu%c", (v + unit - 1) / unit, *name);
}
