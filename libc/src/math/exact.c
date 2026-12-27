#include <fenv.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#include "libm.h"

double fabs(double x) { return dfrom(dbits(x) & ~(1ULL << 63)); }
float fabsf(float x) { return ffrom(fbits(x) & 0x7fffffff); }
long double fabsl(long double x) { return __builtin_fabsl(x); }

double copysign(double x, double y) {
    return dfrom((dbits(x) & ~(1ULL << 63)) | (dbits(y) & (1ULL << 63)));
}
float copysignf(float x, float y) {
    return ffrom((fbits(x) & 0x7fffffff) | (fbits(y) & 0x80000000));
}
long double copysignl(long double x, long double y) {
    return __builtin_copysignl(x, y);
}

double ceil(double x) { return (double)__ld_round(x, RU); }
float ceilf(float x) { return (float)__ld_round(x, RU); }
long double ceill(long double x) { return __ld_round(x, RU); }
double floor(double x) { return (double)__ld_round(x, RD); }
float floorf(float x) { return (float)__ld_round(x, RD); }
long double floorl(long double x) { return __ld_round(x, RD); }
double trunc(double x) { return (double)__ld_round(x, RZ); }
float truncf(float x) { return (float)__ld_round(x, RZ); }
long double truncl(long double x) { return __ld_round(x, RZ); }

long double roundl(long double x) {
    if (!isfinite(x)) {
        return x + x;
    }
    long double t = __ld_round(x, RZ);
    if (fabsl(x - t) >= 0.5L) {
        t += copysignl(1.0L, x);
    }
    return t;
}
double round(double x) { return (double)roundl(x); }
float roundf(float x) { return (float)roundl(x); }

double rint(double x) { return (double)__ld_round(x, __d_mode()); }
float rintf(float x) { return (float)__ld_round(x, __d_mode()); }
long double rintl(long double x) { return __ld_round(x, __ld_mode()); }

double nearbyint(double x) {
    fexcept_t s;
    fegetexceptflag(&s, FE_ALL_EXCEPT);
    double r = rint(x);
    fesetexceptflag(&s, FE_ALL_EXCEPT);
    return r;
}
float nearbyintf(float x) {
    fexcept_t s;
    fegetexceptflag(&s, FE_ALL_EXCEPT);
    float r = rintf(x);
    fesetexceptflag(&s, FE_ALL_EXCEPT);
    return r;
}
long double nearbyintl(long double x) {
    fexcept_t s;
    fegetexceptflag(&s, FE_ALL_EXCEPT);
    long double r = rintl(x);
    fesetexceptflag(&s, FE_ALL_EXCEPT);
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
        if (x == 0) {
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
    return __ld_scale(x, (long double)n);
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
    long double r;
    if (x == 0) {
        r = y < 0 ? -LDBL_TRUE_MIN : LDBL_TRUE_MIN;
    } else {
        r = __ld_step(x, (x < y) == (x > 0));
    }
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
    return __ld_rem(x, y, false);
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
    return __ld_rem(x, y, true);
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
    long double ax = fabsl(x), ay = fabsl(y), r = __ld_rem(x, y, true);
    long double m = ay <= LDBL_MAX / 8 ? __ld_rem(ax, 8 * ay, false) : ax;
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
    return __d_sqrt(x);
}

float sqrtf(float x) {
    if (x < 0) {
        errno = EDOM;
    }
    return __f_sqrt(x);
}

long double sqrtl(long double x) {
    if (x < 0) {
        errno = EDOM;
    }
    return __ld_sqrt(x);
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
long double nanl(const char *tag) { return __ld_nan(payload(tag)); }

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
