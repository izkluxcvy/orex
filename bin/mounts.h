#pragma once
#include <stdio.h>

// Turn each \040 of a field of /proc/mounts or /etc/fstab back into the
// character, in place.
static inline void decode_mount_field(char *text) {
    char *end = text;
    const char *pos = text;
    while (*pos) {
        unsigned code;
        int len = 0;
        if (sscanf(pos, "\\%3o%n", &code, &len) == 1 && len == 4) {
            *end++ = (char)code;
            pos += len;
        } else {
            *end++ = *pos++;
        }
    }
    *end = '\0';
}
