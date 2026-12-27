#include <float.h>
#include <math.h>

#include "libm.h"

#define LN2 0.693147180559945309417232121458176568L

long double sinhl(long double x) {
    long double a = fabsl(x);
    if (!isfinite(x) || a < 0x1p-33L) {
        return x;
    }
    long double r;
    if (a < 1) {
        long double t = expm1l(a);
        r = (t + t / (t + 1)) / 2;
    } else if (a < 11350) {
        long double e = expl(a);
        r = (e - 1 / e) / 2;
    } else {
        long double h = expl(a / 2);
        r = h / 2 * h;
        if (isinf(r)) {
            errno = ERANGE;
        }
    }
    return copysignl(r, x);
}

long double coshl(long double x) {
    long double a = fabsl(x);
    if (isnan(x)) {
        return x + x;
    }
    if (isinf(x)) {
        return a;
    }
    if (a < 1) {
        long double t = expm1l(a);
        return 1 + t * t / (2 * (1 + t));
    }
    if (a < 11350) {
        long double e = expl(a);
        return (e + 1 / e) / 2;
    }
    long double h = expl(a / 2);
    long double r = h / 2 * h;
    if (isinf(r)) {
        errno = ERANGE;
    }
    return r;
}

long double tanhl(long double x) {
    long double a = fabsl(x);
    if (isnan(x)) {
        return x + x;
    }
    if (a < 0x1p-33L) {
        return x;
    }
    if (a > 23) {
        return copysignl(1 - LDBL_MIN, x);
    }
    long double t = expm1l(2 * a);
    return copysignl(t / (t + 2), x);
}

long double asinhl(long double x) {
    long double a = fabsl(x);
    if (!isfinite(x) || a < 0x1p-33L) {
        return x;
    }
    long double r;
    if (a > 0x1p33L) {
        r = logl(a) + LN2;
    } else {
        r = log1pl(a + a * a / (1 + sqrtl(1 + a * a)));
    }
    return copysignl(r, x);
}

long double acoshl(long double x) {
    if (isnan(x)) {
        return x + x;
    }
    if (x < 1) {
        return __edoml((x - x) / (x - x));
    }
    if (isinf(x)) {
        return x;
    }
    if (x < 2) {
        long double t = x - 1;
        return log1pl(t + sqrtl(2 * t + t * t));
    }
    if (x > 0x1p33L) {
        return logl(x) + LN2;
    }
    return logl(2 * x - 1 / (x + sqrtl(x * x - 1)));
}

long double atanhl(long double x) {
    long double a = fabsl(x);
    if (isnan(x)) {
        return x + x;
    }
    if (a > 1) {
        return __edoml((x - x) / (x - x));
    }
    if (a == 1) {
        return __erangel(__polel(x < 0));
    }
    if (a < 0x1p-33L) {
        return x;
    }
    return copysignl(log1pl(2 * a / (1 - a)) / 2, x);
}

long double cbrtl(long double x) {
    if (!isfinite(x) || x == 0) {
        return x + x;
    }
    int e;
    long double m = frexpl(fabsl(x), &e);
    while (e % 3) {
        m /= 2;
        e++;
    }
    long double y = 0.5L + 0.5L * m;
    for (int i = 0; i < 7; i++) {
        y -= (y * y * y - m) / (3 * y * y);
    }
    return copysignl(scalbnl(y, e / 3), x);
}

long double hypotl(long double x, long double y) {
    if (isinf(x) || isinf(y)) {
        return INFINITY;
    }
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    x = fabsl(x);
    y = fabsl(y);
    if (x < y) {
        long double t = x;
        x = y;
        y = t;
    }
    if (y == 0) {
        return x;
    }
    int e;
    frexpl(x, &e);
    x = scalbnl(x, -e);
    y = scalbnl(y, -e);
    long double r = scalbnl(sqrtl(x * x + y * y), e);
    if (isinf(r)) {
        errno = ERANGE;
    }
    return r;
}

double sinh(double x) {
    double r = __tod(sinhl(x));
    if (isinf(r) && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}
float sinhf(float x) {
    float r = __tof(sinhl(x));
    if (isinf(r) && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}
double cosh(double x) {
    double r = (double)coshl(x);
    if (isinf(r) && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}
float coshf(float x) {
    float r = (float)coshl(x);
    if (isinf(r) && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}
double tanh(double x) { return __tod(tanhl(x)); }
float tanhf(float x) { return __tof(tanhl(x)); }
double asinh(double x) { return __tod(asinhl(x)); }
float asinhf(float x) { return __tof(asinhl(x)); }
double acosh(double x) { return __tod(acoshl(x)); }
float acoshf(float x) { return __tof(acoshl(x)); }
double atanh(double x) { return __tod(atanhl(x)); }
float atanhf(float x) { return __tof(atanhl(x)); }
double cbrt(double x) { return __tod(cbrtl(x)); }
float cbrtf(float x) { return __tof(cbrtl(x)); }

double hypot(double x, double y) {
    if (isinf(x) || isinf(y)) {
        return INFINITY;
    }
    long double lx = x, ly = y;
    double r = (double)sqrtl(lx * lx + ly * ly);
    if (isinf(r)) {
        errno = ERANGE;
    }
    return r;
}
float hypotf(float x, float y) {
    if (isinf(x) || isinf(y)) {
        return INFINITY;
    }
    long double lx = x, ly = y;
    float r = (float)sqrtl(lx * lx + ly * ly);
    if (isinf(r)) {
        errno = ERANGE;
    }
    return r;
}
