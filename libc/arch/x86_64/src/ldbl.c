#include <stdint.h>

#include <ldbl.h>

long double __ld_round(long double x, int mode) {
    uint16_t cw, tmp;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    tmp = (uint16_t)((cw & ~0x0c00) | (mode << 10));
    __asm__ __volatile__("fldcw %0" : : "m"(tmp));
    x = __ld_rint(x);
    __asm__ __volatile__("fldcw %0" : : "m"(cw));
    return x;
}

int __ld_mode() {
    uint16_t cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    return (cw >> 10) & 3;
}

int __d_mode() {
    uint32_t csr;
    __asm__ __volatile__("stmxcsr %0" : "=m"(csr));
    return (int)((csr >> 13) & 3);
}

long double __ld_rem(long double x, long double y, bool ieee) {
    uint16_t sw;
    long double r = x;
    do {
        if (ieee) {
            __asm__ __volatile__("fprem1\n\tfnstsw %1"
                                 : "+t"(r), "=a"(sw)
                                 : "u"(y));
        } else {
            __asm__ __volatile__("fprem\n\tfnstsw %1"
                                 : "+t"(r), "=a"(sw)
                                 : "u"(y));
        }
    } while (sw & 0x400); // C2: partial
    return r;
}
