#include <string.h>

void *memset_explicit(void *dst, int c, size_t n) {
    memset(dst, c, n);
    __asm__ __volatile__("" : : "r"(dst) : "memory");
    return dst;
}
