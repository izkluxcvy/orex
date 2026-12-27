#include <float.h>
#include <math.h>
#include <stddef.h>

#include "libm.h"

#define PI_L        0x1.921fb54442d1846ap+1L
#define EULER       0x1.2788cfc6fb618f4ap-1L
#define TWO_OVER_PI 0x1.45f306dc9c882a54p-1L
#define SQRT1_2     0x1.6a09e667f3bcc908p-1L
#define BIG         0x1p1000L
#define ASYM        25

static void miller(long double x, long double *j0, long double *j1,
                   long double *y0, long double *y1) {
    int n = 2 * (((int)x + 60) / 2);
    long double j[n + 2];
    j[n + 1] = 0;
    j[n] = 0x1p-1000L;
    for (int k = n; k >= 1; k--) {
        j[k - 1] = 2 * k / x * j[k] - j[k + 1];
        if (fabsl(j[k - 1]) > BIG) {
            for (int i = k - 1; i <= n + 1; i++) {
                j[i] /= BIG;
            }
        }
    }
    long double norm = j[0];
    for (int k = 2; k <= n; k += 2) {
        norm += 2 * j[k];
    }
    for (int k = 0; k <= n + 1; k++) {
        j[k] /= norm;
    }
    *j0 = j[0];
    *j1 = j[1];
    if (!y0) {
        return;
    }
    long double l = logl(x / 2) + EULER, s0 = 0, s1 = 0;
    for (int k = n / 2 - 1; k >= 1; k--) {
        long double sg = k & 1 ? -1 : 1;
        s0 += sg * j[2 * k] / k;
        s1 += sg * (j[2 * k - 1] - j[2 * k + 1]) / k;
    }
    *y0 = TWO_OVER_PI * (l * j[0] - 2 * s0);
    *y1 = TWO_OVER_PI * (l * j[1] - j[0] / x + s1);
}

static void hankel(int nu, long double x, long double *p, long double *q) {
    long double mu = 4.0L * nu * nu, a = 1, last = 2;
    *p = 1;
    *q = 0;
    for (int k = 1; k < 200; k++) {
        a *= (mu - (2.0L * k - 1) * (2.0L * k - 1)) / (k * 8 * x);
        if (fabsl(a) >= last || fabsl(a) < 0x1p-72L) {
            break;
        }
        last = fabsl(a);
        long double t = (k / 2) & 1 ? -a : a;
        if (k & 1) {
            *q += t;
        } else {
            *p += t;
        }
    }
}

static void asym(int nu, long double x, long double *j, long double *y) {
    long double p, q, s, c;
    hankel(nu, x, &p, &q);
    __sincosl(x, &s, &c);
    long double cp, sp;
    if (nu == 0) {
        cp = (c + s) * SQRT1_2;
        sp = (s - c) * SQRT1_2;
    } else {
        cp = (s - c) * SQRT1_2;
        sp = -(s + c) * SQRT1_2;
    }
    long double f = sqrtl(TWO_OVER_PI / x);
    *j = f * (p * cp - q * sp);
    if (y) {
        *y = f * (p * sp + q * cp);
    }
}

static long double jl(int nu, long double x) {
    long double a = fabsl(x), j0, j1;
    if (isinf(x)) {
        return nu ? copysignl(0, x) : 0;
    }
    if (a < 0x1p-40L) {
        return nu ? x / 2 : 1;
    }
    if (a >= ASYM) {
        asym(nu, a, &j0, NULL);
        return nu && x < 0 ? -j0 : j0;
    }
    miller(a, &j0, &j1, NULL, NULL);
    return nu ? (x < 0 ? -j1 : j1) : j0;
}

static long double yl(int nu, long double x) {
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
        return 0;
    }
    long double j, y0, y1;
    if (x < 0x1p-40L) {
        return nu ? -TWO_OVER_PI / x : TWO_OVER_PI * (logl(x / 2) + EULER);
    }
    if (x >= ASYM) {
        asym(nu, x, &j, &y0);
        return y0;
    }
    miller(x, &j, &j, &y0, &y1);
    if (nu && isinf(y1)) {
        errno = ERANGE;
    }
    return nu ? y1 : y0;
}

double j0(double x) { return isnan(x) ? x + x : __tod(jl(0, x)); }

double j1(double x) {
    if (isnan(x)) {
        return x + x;
    }
    double r = __tod(jl(1, x));
    if (r == 0 && x != 0 && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}

double y0(double x) { return __tod(yl(0, x)); }

double y1(double x) {
    double r = __tod(yl(1, x));
    if (isinf(r) && x > 0) {
        errno = ERANGE;
    }
    return r;
}

double jn(int n, double x) {
    if (isnan(x)) {
        return x + x;
    }
    long double sign = 1;
    if (n < 0) {
        n = -n;
        sign = n & 1 ? -1 : 1;
    }
    if (n == 0) {
        return __tod(sign * jl(0, x));
    }
    if (n == 1) {
        return __tod(sign * jl(1, x));
    }
    long double a = fabsl(x);
    if (x < 0 && (n & 1)) {
        sign = -sign;
    }
    if (a == 0 || isinf(a)) {
        return __tod(sign * 0.0L);
    }
    long double r;
    if (a >= ASYM && n < a) {
        long double jm = jl(0, a), jc = jl(1, a);
        for (int k = 1; k < n; k++) {
            long double jp = 2 * k / a * jc - jm;
            jm = jc;
            jc = jp;
        }
        r = jc;
    } else {
        long double hi = n > a ? n : a;
        int m = 2 * (((int)(hi + 10 * cbrtl(hi)) + 60) / 2);
        long double jp = 0, jc = 0x1p-1000L, norm = 0, want = 0;
        for (int k = m; k >= 1; k--) {
            long double jm = 2 * k / a * jc - jp;
            jp = jc;
            jc = jm;
            if (k - 1 == n) {
                want = jc;
            }
            if (k - 1 >= 2 && !((k - 1) & 1)) {
                norm += 2 * jc;
            }
            if (fabsl(jc) > BIG) {
                jc /= BIG;
                jp /= BIG;
                norm /= BIG;
                want /= BIG;
            }
        }
        norm += jc;
        r = want / norm;
        if (r == 0 && isfinite(a)) {
            errno = ERANGE;
        }
    }
    return __tod(sign * r);
}

double yn(int n, double x) {
    if (isnan(x)) {
        return x + x;
    }
    long double sign = 1;
    if (n < 0) {
        n = -n;
        sign = n & 1 ? -1 : 1;
    }
    if (n == 0) {
        return __tod(sign * yl(0, x));
    }
    if (x <= 0 || isinf(x)) {
        return __tod(sign * yl(1, x));
    }
    long double ym = yl(0, x), yc = yl(1, x);
    for (int k = 1; k < n && !isinf(yc); k++) {
        long double yp = 2 * k / (long double)x * yc - ym;
        ym = yc;
        yc = yp;
    }
    double r = __tod(sign * yc);
    if (isinf(r)) {
        errno = ERANGE;
    }
    return r;
}
