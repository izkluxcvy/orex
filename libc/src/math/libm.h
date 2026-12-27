#pragma once

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdint.h>

static inline uint64_t dbits(double x) {
    union {
        double f;
        uint64_t i;
    } u = {x};
    return u.i;
}

static inline double dfrom(uint64_t i) {
    union {
        uint64_t i;
        double f;
    } u = {i};
    return u.f;
}

static inline uint32_t fbits(float x) {
    union {
        float f;
        uint32_t i;
    } u = {x};
    return u.i;
}

static inline float ffrom(uint32_t i) {
    union {
        uint32_t i;
        float f;
    } u = {i};
    return u.f;
}

union ldshape {
    long double f;
    struct {
        uint64_t m;
        uint16_t se;
    } i;
};

static inline double __edom(double v) {
    errno = EDOM;
    return v;
}

static inline double __erange(double v) {
    errno = ERANGE;
    return v;
}

static inline long double __edoml(long double v) {
    errno = EDOM;
    return v;
}

static inline long double __erangel(long double v) {
    errno = ERANGE;
    return v;
}

static inline long double __oflowl(bool neg) {
    volatile long double h = LDBL_MAX;
    h *= h;
    return neg ? -h : h;
}

static inline long double __uflowl(bool neg) {
    volatile long double t = LDBL_MIN;
    t *= t;
    return neg ? -t : t;
}

static inline long double __polel(bool neg) {
    volatile long double z = 0;
    return (neg ? -1 : 1) / z;
}

static inline double __tod(long double r) {
    if (r != 0 && fabsl(r) < DBL_MIN) {
        volatile double t = DBL_MIN;
        t *= t;
    }
    return (double)r;
}

static inline float __tof(long double r) {
    if (r != 0 && fabsl(r) < FLT_MIN) {
        volatile float t = FLT_MIN;
        t *= t;
    }
    return (float)r;
}

double __check(double r, double x);
float __checkf(float r, float x);
long double __checkl(long double r, long double x);

static inline long double __x87_f2xm1(long double x) {
    __asm__("f2xm1" : "+t"(x));
    return x;
}

static inline long double __x87_fscale(long double x, long double n) {
    __asm__("fscale" : "+t"(x) : "u"(n));
    return x;
}

static inline long double __x87_fyl2x(long double y, long double x) {
    long double r;
    __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

static inline long double __x87_fyl2xp1(long double y, long double x) {
    long double r;
    __asm__("fyl2xp1" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

static inline long double __x87_fpatan(long double y, long double x) {
    long double r;
    __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)");
    return r;
}

static inline long double __x87_frndint(long double x) {
    __asm__("frndint" : "+t"(x));
    return x;
}

int __rem_pio2l(long double x, long double *hi, long double *lo);
void __sincosl(long double x, long double *s, long double *c);

static inline void __two_sum(long double a, long double b, long double *hi,
                             long double *lo) {
    long double s = a + b, bb = s - a;
    *hi = s;
    *lo = (a - (s - bb)) + (b - bb);
}

static inline void __split(long double a, long double *hi, long double *lo) {
    long double c = a * 0x1.00000001p32L;
    *hi = c - (c - a);
    *lo = a - *hi;
}

static inline void __two_prod(long double a, long double b, long double *hi,
                              long double *lo) {
    long double ah, al, bh, bl, p = a * b;
    __split(a, &ah, &al);
    __split(b, &bh, &bl);
    *hi = p;
    *lo = ((ah * bh - p) + ah * bl + al * bh) + al * bl;
}

long double __exp2_hl(long double hi, long double lo);
void __log2_hl(long double x, long double *hi, long double *lo);

#define LOG2E_H 0x1.71547652b82fe178p+0L
#define LOG2E_L -0x1.05e004be5b8b05dcp-65L
