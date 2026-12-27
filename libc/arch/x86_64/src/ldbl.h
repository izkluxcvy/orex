#pragma once

#include <stdint.h>

// long double: x87 80-bit extended

union ldshape {
    long double f;
    struct {
        uint64_t m; // integer bit at 63
        uint16_t se;
    } i;
};

// |x| = m * 2^(e - 63)
static inline uint64_t __ld_mant(long double x, int *e) {
    union ldshape u = {x};
    int b = u.i.se & 0x7fff;
    *e = (b ? b : 1) - 16383;
    return u.i.m;
}

static inline long double __ld_nan(uint64_t payload) {
    union ldshape u;
    u.i.se = 0x7fff;
    u.i.m = 0xc000000000000000ULL | (payload & ((1ULL << 62) - 1));
    return u.f;
}

// x with the lower half of its significand cleared
static inline long double __ld_high(long double x) {
    union ldshape u = {x};
    u.i.m &= 0xffffffff00000000ULL;
    return u.f;
}

// Next value away from zero or toward it, for x != 0
static inline long double __ld_step(long double x, bool away) {
    union ldshape u = {x};
    if (away) {
        if (++u.i.m == 0) {
            u.i.m = 1ULL << 63;
            u.i.se++;
        } else if (u.i.m == 1ULL << 63 && !(u.i.se & 0x7fff)) {
            u.i.se++;
        }
    } else {
        if ((u.i.se & 0x7fff) && u.i.m == 1ULL << 63) {
            u.i.se--;
            u.i.m = (u.i.se & 0x7fff) ? ~0ULL : (1ULL << 63) - 1;
        } else {
            u.i.m--;
        }
    }
    return u.f;
}

// 2^x - 1, |x| <= 1
static inline long double __ld_exp2m1(long double x) {
    __asm__("f2xm1" : "+t"(x));
    return x;
}

// x * 2^n, n an integer
static inline long double __ld_scale(long double x, long double n) {
    __asm__("fscale" : "+t"(x) : "u"(n));
    return x;
}

// y * log2(x)
static inline long double __ld_ylog2(long double y, long double x) {
    long double r;
    __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

// y * log2(1 + x)
static inline long double __ld_ylog2p1(long double y, long double x) {
    long double r;
    __asm__("fyl2xp1" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

static inline long double __ld_atan2(long double y, long double x) {
    long double r;
    __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

// Round in the current mode
static inline long double __ld_rint(long double x) {
    __asm__("frndint" : "+t"(x));
    return x;
}

static inline long double __ld_sqrt(long double x) {
    __asm__("fsqrt" : "+t"(x));
    return x;
}

static inline double __d_sqrt(double x) {
    __asm__("sqrtsd %0, %0" : "+x"(x));
    return x;
}

static inline float __f_sqrt(float x) {
    __asm__("sqrtss %0, %0" : "+x"(x));
    return x;
}

// Rounding modes
#define RN 0 // to nearest
#define RD 1 // down
#define RU 2 // up
#define RZ 3 // toward zero

int __ld_mode(); // of long double
int __d_mode();  // of double and float
long double __ld_round(long double x, int mode);

// Exact remainder, with the quotient rounded to nearest (ieee) or toward zero
long double __ld_rem(long double x, long double y, bool ieee);
