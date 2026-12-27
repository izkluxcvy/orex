#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdint.h>

#include "libm.h"

#define LN2   0.693147180559945309417232121458176568L
#define LOG2E 1.44269504088896340735992468100189214L
#define LG2   0.301029995663981195213738894724493027L
#define L2H   0x1.62e42fefa39ep-1L
#define L2L   0x1.e6af278ece600fccp-50L

long double expl(long double x) {
    if (!isfinite(x)) {
        return x == -INFINITY ? 0 : x + x;
    }
    if (x > 11357.0L) {
        return __erangel(__oflowl(0));
    }
    if (x < -11400.0L) {
        return __erangel(__uflowl(0));
    }
    long double n = __ld_rint(x * LOG2E);
    long double r = n == 0 ? x : (x - n * L2H) - n * L2L;
    long double e = __ld_exp2m1(r * LOG2E) + 1;
    return __ld_scale(e, n);
}

long double exp2l(long double x) {
    if (!isfinite(x)) {
        return x == -INFINITY ? 0 : x + x;
    }
    if (x >= 16384) {
        return __erangel(__oflowl(0));
    }
    if (x <= -16384) {
        return __erangel(__uflowl(0));
    }
    long double n = __ld_rint(x);
    return __ld_scale(__ld_exp2m1(x - n) + 1, n);
}

long double expm1l(long double x) {
    if (!isfinite(x)) {
        return x == -INFINITY ? -1 : x + x;
    }
    if (fabsl(x) <= 0.6931L) {
        return __ld_exp2m1(x * LOG2E);
    }
    if (x < -46) {
        return -1.0L + LDBL_MIN;
    }
    if (x > 11357.0L) {
        return __erangel(__oflowl(0));
    }
    return expl(x) - 1;
}

static long double logbase(long double x, long double k) {
    if (isnan(x)) {
        return x + x;
    }
    if (x < 0) {
        return __edoml((x - x) / (x - x));
    }
    if (x == 0) {
        return __erangel(__polel(1));
    }
    if (isinf(x)) {
        return x;
    }
    if (x > 0.71L && x < 1.29L) {
        return __ld_ylog2p1(k, x - 1);
    }
    return __ld_ylog2(k, x);
}

long double logl(long double x) { return logbase(x, LN2); }
long double log2l(long double x) { return logbase(x, 1.0L); }
long double log10l(long double x) { return logbase(x, LG2); }

long double log1pl(long double x) {
    if (isnan(x)) {
        return x + x;
    }
    if (x < -1) {
        return __edoml((x - x) / (x - x));
    }
    if (x == -1) {
        return __erangel(__polel(1));
    }
    if (isinf(x)) {
        return x;
    }
    if (fabsl(x) < 0.29L) {
        return __ld_ylog2p1(LN2, x);
    }
    return __ld_ylog2(LN2, 1 + x);
}

static int yclass(long double y) {
    if (!isfinite(y) || truncl(y) != y) {
        return 0;
    }
    if (fabsl(y) >= 0x1p64L) {
        return 2;
    }
    return fmodl(y, 2) != 0 ? 1 : 2;
}

static long double ipow(long double x, uint64_t n, int *exact) {
    fexcept_t saved;
    fegetexceptflag(&saved, FE_ALL_EXCEPT);
    feclearexcept(FE_ALL_EXCEPT);

    long double r = 1;
    while (n) {
        if (n & 1) {
            r *= x;
        }
        n >>= 1;
        if (n) {
            x *= x;
        }
    }

    int raised = fetestexcept(FE_ALL_EXCEPT);
    *exact = !raised;
    fesetexceptflag(&saved, FE_ALL_EXCEPT);
    if (raised) {
        feraiseexcept(raised);
    }
    return r;
}

long double __exp2_hl(long double hi, long double lo) {
    long double n = __ld_rint(hi + lo);
    long double f = (hi - n) + lo;
    return __ld_scale(__ld_exp2m1(f) + 1, n);
}

void __log2_hl(long double x, long double *hi, long double *lo) {
    int k;
    long double m = frexpl(x, &k) * 2;
    k--;
    if (m > 1.41421356237309504880L) {
        m /= 2;
        k++;
    }
    long double f = m - 1, gh, gl, sh, sl, p, pe;
    __two_sum(m, 1, &gh, &gl);
    sh = f / gh;
    __two_prod(sh, gh, &p, &pe);
    sl = (((f - p) - pe) - sh * gl) / gh;

    long double z = sh * sh, t = 0;
    for (int i = 27; i >= 3; i -= 2) {
        t = t * z + 1.0L / i;
    }
    long double lh, ll;
    __two_sum(2 * sh, 2 * sl + 2 * sh * z * t, &lh, &ll);

    long double ph, pl;
    __two_prod(lh, LOG2E_H, &ph, &pl);
    pl += lh * LOG2E_L + ll * LOG2E_H;
    long double ah, al;
    __two_sum(k, ph, &ah, &al);
    __two_sum(ah, al + pl, hi, lo);
}

static long double powpos(long double x, long double y) {
    long double lh, ll, th, tl;
    __log2_hl(x, &lh, &ll);
    if (fabsl(y) > 0x1p16000L) {
        return (y > 0) == (lh > 0) ? __oflowl(0) : __uflowl(0);
    }
    __two_prod(y, lh, &th, &tl);
    tl += y * ll;
    if (fabsl(th) > 20000) {
        return th > 0 ? __oflowl(0) : __uflowl(0);
    }
    return __exp2_hl(th, tl);
}

long double powl(long double x, long double y) {
    if (y == 0 || x == 1) {
        return 1;
    }
    if (isnan(x) || isnan(y)) {
        return x + y;
    }
    int yc = yclass(y);
    if (isinf(y)) {
        if (x == -1) {
            return 1;
        }
        return (fabsl(x) < 1) == (y < 0) ? INFINITY : 0.0L;
    }
    if (isinf(x)) {
        long double r = y < 0 ? 0.0L : INFINITY;
        return x < 0 && yc == 1 ? -r : r;
    }
    if (x == 0) {
        if (y < 0) {
            errno = ERANGE;
            return __polel(yc == 1 && signbit(x));
        }
        return yc == 1 ? x : 0.0L;
    }
    long double sign = 1;
    if (x < 0) {
        if (!yc) {
            return __edoml((x - x) / (x - x));
        }
        x = -x;
        sign = yc == 1 ? -1 : 1;
    }
    long double r;
    int exact = 0;
    if (yc && y > 0 && y <= 64) {
        r = ipow(x, (uint64_t)y, &exact);
    }
    if (!exact) {
        r = powpos(x, y);
    }
    if (isinf(r) || r == 0) {
        errno = ERANGE;
    }
    return sign * r;
}

static double tod(long double r, long double x) {
    double v = __tod(r);
    if (isfinite(x) && (isinf(v) || (v == 0 && r != 0))) {
        errno = ERANGE;
    }
    return v;
}

static float tof(long double r, long double x) {
    float v = __tof(r);
    if (isfinite(x) && (isinf(v) || (v == 0 && r != 0))) {
        errno = ERANGE;
    }
    return v;
}

double exp(double x) { return tod(expl(x), x); }
float expf(float x) { return tof(expl(x), x); }
double exp2(double x) { return tod(exp2l(x), x); }
float exp2f(float x) { return tof(exp2l(x), x); }
double expm1(double x) { return tod(expm1l(x), x); }
float expm1f(float x) { return tof(expm1l(x), x); }

double log(double x) { return __tod(logl(x)); }
float logf(float x) { return __tof(logl(x)); }
double log2(double x) { return __tod(log2l(x)); }
float log2f(float x) { return __tof(log2l(x)); }
double log10(double x) { return __tod(log10l(x)); }
float log10f(float x) { return __tof(log10l(x)); }
double log1p(double x) { return __tod(log1pl(x)); }
float log1pf(float x) { return __tof(log1pl(x)); }

double pow(double x, double y) {
    long double r = powl(x, y);
    double v = __tod(r);
    if (isfinite(x) && isfinite(y) &&
        ((isinf(v) && !isinf(r)) || (v == 0 && r != 0))) {
        errno = ERANGE;
    }
    return v;
}

float powf(float x, float y) {
    long double r = powl(x, y);
    float v = __tof(r);
    if (isfinite(x) && isfinite(y) &&
        ((isinf(v) && !isinf(r)) || (v == 0 && r != 0))) {
        errno = ERANGE;
    }
    return v;
}
