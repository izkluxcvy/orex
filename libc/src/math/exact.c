#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "libm.h"

double fabs(double x) { return dfrom(dbits(x) & ~(1ULL << 63)); }
float fabsf(float x) { return ffrom(fbits(x) & 0x7fffffff); }
long double fabsl(long double x) {
    union ldshape u = {x};
    u.i.se &= 0x7fff;
    return u.f;
}

double copysign(double x, double y) {
    return dfrom((dbits(x) & ~(1ULL << 63)) | (dbits(y) & (1ULL << 63)));
}
float copysignf(float x, float y) {
    return ffrom((fbits(x) & 0x7fffffff) | (fbits(y) & 0x80000000));
}
long double copysignl(long double x, long double y) {
    union ldshape u = {x}, v = {y};
    u.i.se = (uint16_t)((u.i.se & 0x7fff) | (v.i.se & 0x8000));
    return u.f;
}

static long double rnd(long double x, int mode) {
    uint16_t cw, tmp;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    tmp = (uint16_t)((cw & ~0x0c00) | (mode << 10));
    __asm__ __volatile__("fldcw %0" ::"m"(tmp));
    x = __x87_frndint(x);
    __asm__ __volatile__("fldcw %0" ::"m"(cw));
    return x;
}

#define RN 0
#define RD 1
#define RU 2
#define RZ 3

static int sse_mode(void) {
    uint32_t csr;
    __asm__ __volatile__("stmxcsr %0" : "=m"(csr));
    return (int)((csr >> 13) & 3);
}

static int x87_mode(void) {
    uint16_t cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    return (cw >> 10) & 3;
}

double ceil(double x) { return (double)rnd(x, RU); }
float ceilf(float x) { return (float)rnd(x, RU); }
long double ceill(long double x) { return rnd(x, RU); }
double floor(double x) { return (double)rnd(x, RD); }
float floorf(float x) { return (float)rnd(x, RD); }
long double floorl(long double x) { return rnd(x, RD); }
double trunc(double x) { return (double)rnd(x, RZ); }
float truncf(float x) { return (float)rnd(x, RZ); }
long double truncl(long double x) { return rnd(x, RZ); }

long double roundl(long double x) {
    if (!isfinite(x)) {
        return x + x;
    }
    long double t = rnd(x, RZ);
    if (fabsl(x - t) >= 0.5L) {
        t += copysignl(1.0L, x);
    }
    return t;
}
double round(double x) { return (double)roundl(x); }
float roundf(float x) { return (float)roundl(x); }

double rint(double x) { return (double)rnd(x, sse_mode()); }
float rintf(float x) { return (float)rnd(x, sse_mode()); }
long double rintl(long double x) { return rnd(x, x87_mode()); }

static uint64_t save_flags(void) {
    uint32_t csr;
    uint16_t sw;
    __asm__ __volatile__("stmxcsr %0" : "=m"(csr));
    __asm__ __volatile__("fnstsw %0" : "=a"(sw));
    return csr | (uint64_t)(sw & 0x3f) << 32;
}

static void restore_flags(uint64_t saved) {
    struct {
        uint16_t cw, pad0, sw, pad1;
        uint32_t rest[5];
    } env;
    __asm__ __volatile__("fnstenv %0" : "=m"(env));
    env.sw = (uint16_t)((env.sw & ~0x3f) | (saved >> 32));
    __asm__ __volatile__("fldenv %0" ::"m"(env));
    uint32_t csr = (uint32_t)saved;
    __asm__ __volatile__("ldmxcsr %0" ::"m"(csr));
}

double nearbyint(double x) {
    uint64_t s = save_flags();
    double r = rint(x);
    restore_flags(s);
    return r;
}
float nearbyintf(float x) {
    uint64_t s = save_flags();
    float r = rintf(x);
    restore_flags(s);
    return r;
}
long double nearbyintl(long double x) {
    uint64_t s = save_flags();
    long double r = rintl(x);
    restore_flags(s);
    return r;
}

static long long to_ll(long double r, long long min, long long max) {
    if (!(r >= (long double)min && r <= (long double)max)) {
        volatile double z = 0.0;
        z = z / z;
        (void)z;
        return min;
    }
    return (long long)r;
}

long lrint(double x) { return (long)to_ll(rint(x), LONG_MIN, LONG_MAX); }
long lrintf(float x) { return (long)to_ll(rintf(x), LONG_MIN, LONG_MAX); }
long lrintl(long double x) { return (long)to_ll(rintl(x), LONG_MIN, LONG_MAX); }
long long llrint(double x) { return to_ll(rint(x), LLONG_MIN, LLONG_MAX); }
long long llrintf(float x) { return to_ll(rintf(x), LLONG_MIN, LLONG_MAX); }
long long llrintl(long double x) {
    return to_ll(rintl(x), LLONG_MIN, LLONG_MAX);
}
long lround(double x) { return (long)to_ll(roundl(x), LONG_MIN, LONG_MAX); }
long lroundf(float x) { return (long)to_ll(roundl(x), LONG_MIN, LONG_MAX); }
long lroundl(long double x) {
    return (long)to_ll(roundl(x), LONG_MIN, LONG_MAX);
}
long long llround(double x) { return to_ll(roundl(x), LLONG_MIN, LLONG_MAX); }
long long llroundf(float x) { return to_ll(roundl(x), LLONG_MIN, LLONG_MAX); }
long long llroundl(long double x) {
    return to_ll(roundl(x), LLONG_MIN, LLONG_MAX);
}

long double modfl(long double x, long double *ip) {
    long double t = truncl(x);
    *ip = t;
    if (isinf(x)) {
        return copysignl(0.0L, x);
    }
    return copysignl(isnan(x) ? x : x - t, x);
}
double modf(double x, double *ip) {
    long double i, f = modfl(x, &i);
    *ip = (double)i;
    return (double)f;
}
float modff(float x, float *ip) {
    long double i, f = modfl(x, &i);
    *ip = (float)i;
    return (float)f;
}

long double frexpl(long double x, int *e) {
    union ldshape u = {x};
    int ex = u.i.se & 0x7fff;
    if (!ex) {
        if (!u.i.m) {
            *e = 0;
            return x;
        }
        u.f = x * 0x1p64L;
        ex = (u.i.se & 0x7fff) - 64;
    } else if (ex == 0x7fff) {
        *e = 0;
        return x;
    }
    *e = ex - 0x3ffe;
    u.i.se = (uint16_t)((u.i.se & 0x8000) | 0x3ffe);
    return u.f;
}
double frexp(double x, int *e) { return (double)frexpl(x, e); }
float frexpf(float x, int *e) { return (float)frexpl(x, e); }

long double scalbnl(long double x, int n) {
    if (n > 40000) {
        n = 40000;
    } else if (n < -40000) {
        n = -40000;
    }
    return __x87_fscale(x, (long double)n);
}

double scalbn(double x, int n) {
    if (n > 3000) {
        n = 3000;
    } else if (n < -3000) {
        n = -3000;
    }
    double y = x;
    if (n > 1023) {
        y *= 0x1p1023;
        n -= 1023;
        if (n > 1023) {
            y *= 0x1p1023;
            n -= 1023;
            if (n > 1023) {
                n = 1023;
            }
        }
    } else if (n < -1022) {
        y *= 0x1p-1022 * 0x1p53;
        n += 1022 - 53;
        if (n < -1022) {
            y *= 0x1p-1022 * 0x1p53;
            n += 1022 - 53;
            if (n < -1022) {
                n = -1022;
            }
        }
    }
    return y * dfrom((uint64_t)(0x3ff + n) << 52);
}

float scalbnf(float x, int n) { return (float)scalbn((double)x, n); }

double scalbln(double x, long n) {
    return scalbn(x, n > INT_MAX ? INT_MAX : n < INT_MIN ? INT_MIN : (int)n);
}
float scalblnf(float x, long n) {
    return scalbnf(x, n > INT_MAX ? INT_MAX : n < INT_MIN ? INT_MIN : (int)n);
}
long double scalblnl(long double x, long n) {
    return scalbnl(x, n > INT_MAX ? INT_MAX : n < INT_MIN ? INT_MIN : (int)n);
}
double ldexp(double x, int n) { return scalbn(x, n); }
float ldexpf(float x, int n) { return scalbnf(x, n); }
long double ldexpl(long double x, int n) { return scalbnl(x, n); }

static void invalid(void) {
    volatile double z = 0.0;
    z = z / z;
    (void)z;
    errno = EDOM;
}

int ilogbl(long double x) {
    if (x == 0) {
        invalid();
        return FP_ILOGB0;
    }
    if (isnan(x)) {
        invalid();
        return FP_ILOGBNAN;
    }
    if (isinf(x)) {
        invalid();
        return INT_MAX;
    }
    int e;
    frexpl(x, &e);
    return e - 1;
}
int ilogb(double x) { return ilogbl(x); }
int ilogbf(float x) { return ilogbl(x); }

long double logbl(long double x) {
    if (x == 0) {
        errno = ERANGE;
        return __polel(1);
    }
    if (!isfinite(x)) {
        return x * x;
    }
    int e;
    frexpl(x, &e);
    return e - 1;
}
double logb(double x) { return (double)logbl(x); }
float logbf(float x) { return (float)logbl(x); }

double nextafter(double x, double y) {
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    if (x == y) {
        return y;
    }
    uint64_t i = dbits(x);
    if (x == 0) {
        i = (dbits(y) & (1ULL << 63)) | 1;
    } else if ((x < y) == (x > 0)) {
        i++;
    } else {
        i--;
    }
    double r = dfrom(i);
    if (!isfinite(r) || fpclassify(r) == FP_SUBNORMAL || r == 0) {
        errno = ERANGE;
        isinf(r) ? __oflowl(0) : __uflowl(0);
    }
    return r;
}

float nextafterf(float x, float y) {
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    if (x == y) {
        return y;
    }
    uint32_t i = fbits(x);
    if (x == 0) {
        i = (fbits(y) & 0x80000000) | 1;
    } else if ((x < y) == (x > 0)) {
        i++;
    } else {
        i--;
    }
    float r = ffrom(i);
    if (!isfinite(r) || fpclassify(r) == FP_SUBNORMAL || r == 0) {
        errno = ERANGE;
        isinf(r) ? __oflowl(0) : __uflowl(0);
    }
    return r;
}

long double nextafterl(long double x, long double y) {
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    if (x == y) {
        return y;
    }
    union ldshape u = {x};
    if (x == 0) {
        u.i.m = 1;
        u.i.se = (uint16_t)(y < 0 ? 0x8000 : 0);
    } else if ((x < y) == (x > 0)) { // away from zero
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
    long double r = u.f;
    if (!isfinite(r) || fpclassify(r) == FP_SUBNORMAL || r == 0) {
        errno = ERANGE;
        isinf(r) ? __oflowl(0) : __uflowl(0);
    }
    return r;
}

double nexttoward(double x, long double y) {
    if (isnan(x) || isnan(y)) {
        return (double)(x + y);
    }
    if ((long double)x == y) {
        return (double)y;
    }
    return nextafter(x, (long double)x < y ? INFINITY : -INFINITY);
}

float nexttowardf(float x, long double y) {
    if (isnan(x) || isnan(y)) {
        return (float)(x + y);
    }
    if ((long double)x == y) {
        return (float)y;
    }
    return nextafterf(x, (long double)x < y ? INFINITY : -INFINITY);
}

long double nexttowardl(long double x, long double y) {
    return nextafterl(x, y);
}

double fmax(double x, double y) {
    return isnan(x)     ? y
           : isnan(y)   ? x
           : x > y      ? x
           : y > x      ? y
           : signbit(x) ? y
                        : x;
}
float fmaxf(float x, float y) {
    return isnan(x)     ? y
           : isnan(y)   ? x
           : x > y      ? x
           : y > x      ? y
           : signbit(x) ? y
                        : x;
}
long double fmaxl(long double x, long double y) {
    return isnan(x)     ? y
           : isnan(y)   ? x
           : x > y      ? x
           : y > x      ? y
           : signbit(x) ? y
                        : x;
}
double fmin(double x, double y) {
    return isnan(x)     ? y
           : isnan(y)   ? x
           : x < y      ? x
           : y < x      ? y
           : signbit(x) ? x
                        : y;
}
float fminf(float x, float y) {
    return isnan(x)     ? y
           : isnan(y)   ? x
           : x < y      ? x
           : y < x      ? y
           : signbit(x) ? x
                        : y;
}
long double fminl(long double x, long double y) {
    return isnan(x)     ? y
           : isnan(y)   ? x
           : x < y      ? x
           : y < x      ? y
           : signbit(x) ? x
                        : y;
}

double fdim(double x, double y) {
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    return x > y ? __check(x - y, isinf(y) ? y : x) : 0;
}
float fdimf(float x, float y) {
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    return x > y ? __checkf(x - y, isinf(y) ? y : x) : 0;
}
long double fdiml(long double x, long double y) {
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    return x > y ? __checkl(x - y, isinf(y) ? y : x) : 0;
}

static long double prem(long double x, long double y, int ieee, int *q) {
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
    } while (sw & 0x400);
    if (q) {
        *q = ((sw >> 8) & 1) << 2 | ((sw >> 14) & 1) << 1 | ((sw >> 9) & 1);
    }
    return r;
}

static int bad_rem(long double x, long double y) {
    return isnan(x) || isnan(y) || isinf(x) || y == 0;
}

long double fmodl(long double x, long double y) {
    if (bad_rem(x, y)) {
        if (!isnan(x) && !isnan(y)) {
            errno = EDOM;
        }
        return (x * y) / (x * y);
    }
    return prem(x, y, 0, NULL);
}
double fmod(double x, double y) { return (double)fmodl(x, y); }
float fmodf(float x, float y) { return (float)fmodl(x, y); }

long double remainderl(long double x, long double y) {
    if (bad_rem(x, y)) {
        if (!isnan(x) && !isnan(y)) {
            errno = EDOM;
        }
        return (x * y) / (x * y);
    }
    return prem(x, y, 1, NULL);
}
double remainder(double x, double y) { return (double)remainderl(x, y); }
float remainderf(float x, float y) { return (float)remainderl(x, y); }

long double remquol(long double x, long double y, int *quo) {
    *quo = 0;
    if (bad_rem(x, y)) {
        if (!isnan(x) && !isnan(y)) {
            errno = EDOM;
        }
        return (x * y) / (x * y);
    }
    long double ax = fabsl(x), ay = fabsl(y), r = prem(x, y, 1, NULL);
    long double m = ay <= LDBL_MAX / 8 ? prem(ax, 8 * ay, 0, NULL) : ax;
    int q =
        (int)rintl((m - fabsl(r) * (signbit(r) != signbit(x) ? -1 : 1)) / ay);
    q &= 7;
    if (!q && ax > ay / 2) {
        q = 8;
    }
    *quo = (signbit(x) != signbit(y)) ? -q : q;
    return r;
}
double remquo(double x, double y, int *q) { return (double)remquol(x, y, q); }
float remquof(float x, float y, int *q) { return (float)remquol(x, y, q); }

double sqrt(double x) {
    if (x < 0) {
        errno = EDOM;
    }
    __asm__("sqrtsd %0, %0" : "+x"(x));
    return x;
}

float sqrtf(float x) {
    if (x < 0) {
        errno = EDOM;
    }
    __asm__("sqrtss %0, %0" : "+x"(x));
    return x;
}

long double sqrtl(long double x) {
    if (x < 0) {
        errno = EDOM;
    }
    __asm__("fsqrt" : "+t"(x));
    return x;
}

static uint64_t payload(const char *tag) {
    return tag ? strtoull(tag, NULL, 0) : 0;
}

double nan(const char *tag) {
    return dfrom(0x7ff8000000000000ULL | (payload(tag) & ((1ULL << 51) - 1)));
}
float nanf(const char *tag) {
    return ffrom(0x7fc00000 | ((uint32_t)payload(tag) & ((1U << 22) - 1)));
}
long double nanl(const char *tag) {
    union ldshape u;
    u.i.se = 0x7fff;
    u.i.m = 0xc000000000000000ULL | (payload(tag) & ((1ULL << 62) - 1));
    return u.f;
}

double __check(double r, double x) {
    if (isinf(r) && isfinite(x)) {
        errno = ERANGE;
    } else if (r == 0 && x != 0) {
        errno = ERANGE;
    }
    return r;
}
float __checkf(float r, float x) {
    if ((isinf(r) && isfinite(x)) || (r == 0 && x != 0)) {
        errno = ERANGE;
    }
    return r;
}
long double __checkl(long double r, long double x) {
    if ((isinf(r) && isfinite(x)) || (r == 0 && x != 0)) {
        errno = ERANGE;
    }
    return r;
}
