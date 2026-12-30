#include <stddef.h>
#include <stdint.h>

#include <memcmp.h>

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *a_bytes = a, *b_bytes = b;
    for (size_t i = 0; i < n; i++) {
        if (a_bytes[i] != b_bytes[i]) {
            return a_bytes[i] - b_bytes[i];
        }
    }
    return 0;
}
