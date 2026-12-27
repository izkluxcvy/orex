#include <complex.h>
#include <float.h>
#include <math.h>

#include "libm.h"

typedef long double _Complex LC;

#define MK(x, y) __builtin_complex((long double)(x), (long double)(y))
#define PI_L     0x1.921fb54442d1846ap+1L
#define PIO2_L   0x1.921fb54442d1846ap+0L
#define PIO4_L   0x1.921fb54442d1846ap-1L
#define LN2_L    0x1.62e42fefa39ef358p-1L

long double creall(LC z) { return __real__ z; }
long double cimagl(LC z) { return __imag__ z; }
LC conjl(LC z) { return MK(__real__ z, -__imag__ z); }
long double cabsl(LC z) { return hypotl(__real__ z, __imag__ z); }
long double cargl(LC z) { return atan2l(__imag__ z, __real__ z); }

LC cprojl(LC z) {
    if (isinf(__real__ z) || isinf(__imag__ z)) {
        return MK(INFINITY, copysignl(0, __imag__ z));
    }
    return z;
}

LC cexpl(LC z) {
    long double x = __real__ z, y = __imag__ z, s, c;
    if (y == 0) {
        return MK(expl(x), y);
    }
    if (isinf(x)) {
        if (!isfinite(y)) {
            return x > 0 ? MK(x, y - y) : MK(0, copysignl(0, y));
        }
        __sincosl(y, &s, &c);
        return x > 0 ? MK(x * c, x * s) : MK(0 * c, 0 * s);
    }
    if (isnan(x) || !isfinite(y)) {
        return MK(x + (y - y), x + (y - y));
    }
    __sincosl(y, &s, &c);
    if (x > 11000) {
        long double h = expl(x / 2);
        return MK(c * h * h, s * h * h);
    }
    long double e = expl(x);
    return MK(e * c, e * s);
}

static long double loghypot(long double x, long double y) {
    long double ax = fabsl(x), ay = fabsl(y);
    if (ax < ay) {
        long double t = ax;
        ax = ay;
        ay = t;
    }
    if (ax > 0.7L && ax < 1.42L && ay < 1) {
        long double xh, xl, yh, yl;
        __two_prod(ax, ax, &xh, &xl);
        __two_prod(ay, ay, &yh, &yl);
        return log1pl(((xh - 1) + yh) + (xl + yl)) / 2;
    }
    return logl(hypotl(ax, ay));
}

LC clogl(LC z) {
    long double x = __real__ z, y = __imag__ z;
    if (isnan(x) || isnan(y)) {
        return MK(isinf(x) || isinf(y) ? INFINITY : NAN, NAN);
    }
    if (x == 0 && y == 0) {
        return MK(__polel(1), atan2l(y, x));
    }
    return MK(loghypot(x, y), atan2l(y, x));
}

LC csqrtl(LC z) {
    long double x = __real__ z, y = __imag__ z;
    if (isinf(y)) {
        return MK(INFINITY, y);
    }
    if (isnan(x)) {
        return MK(x, x + y);
    }
    if (isinf(x)) {
        if (x > 0) {
            return MK(x, isnan(y) ? y : copysignl(0, y));
        }
        return MK(isnan(y) ? y : 0, copysignl(INFINITY, y));
    }
    if (isnan(y)) {
        return MK(y, y);
    }
    if (x == 0 && y == 0) {
        return MK(0, y);
    }
    int scale = 0;
    long double ax = fabsl(x), ay = fabsl(y);
    if (ax > 0x1p16000L || ay > 0x1p16000L) {
        ax /= 4;
        ay /= 4;
        scale = 1;
    } else if (ax < 0x1p-16000L && ay < 0x1p-16000L) {
        ax *= 0x1p128L;
        ay *= 0x1p128L;
        scale = -1;
    }
    long double t = sqrtl((ax + hypotl(ax, ay)) / 2);
    long double u = ay / (2 * t);
    if (scale > 0) {
        t *= 2;
        u *= 2;
    } else if (scale < 0) {
        t *= 0x1p-64L;
        u *= 0x1p-64L;
    }
    return x >= 0 ? MK(t, copysignl(u, y)) : MK(u, copysignl(t, y));
}

LC cpowl(LC z, LC w) {
    if (__imag__ w == 0 && __real__ w > 0 && __real__ z == 0 &&
        __imag__ z == 0) {
        return MK(0, 0);
    }
    return cexpl(w * clogl(z));
}

LC csinhl(LC z) {
    long double x = __real__ z, y = __imag__ z, s, c;
    if (y == 0) {
        return MK(sinhl(x), y);
    }
    if (x == 0) {
        return MK(isfinite(y) ? x * cosl(y) : x, sinl(y) + (y - y));
    }
    if (isinf(x) && !isfinite(y)) {
        return MK(x, y - y);
    }
    __sincosl(y, &s, &c);
    return MK(sinhl(x) * c, coshl(x) * s);
}

LC ccoshl(LC z) {
    long double x = __real__ z, y = __imag__ z, s, c;
    if (y == 0) {
        return MK(coshl(x), copysignl(0, x) * y);
    }
    if (x == 0) {
        return MK(cosl(y), isfinite(y) ? x * sinl(y) : copysignl(0, x));
    }
    if (isinf(x) && !isfinite(y)) {
        return MK(INFINITY, y - y);
    }
    __sincosl(y, &s, &c);
    return MK(coshl(x) * c, sinhl(x) * s);
}

LC ctanhl(LC z) {
    long double x = __real__ z, y = __imag__ z;
    if (isnan(x)) {
        return MK(x, y == 0 ? y : x);
    }
    if (isinf(x)) {
        long double s = isfinite(y) ? sinl(2 * y) : 0;
        return MK(copysignl(1, x), copysignl(0, s == 0 ? y : s));
    }
    if (!isfinite(y)) {
        return MK(x == 0 ? x : y - y, y - y);
    }
    if (fabsl(x) > 23) {
        long double s, c;
        __sincosl(y, &s, &c);
        return MK(copysignl(1, x), 4 * s * c * expl(-2 * fabsl(x)));
    }
    long double t = tanl(y), b = 1 + t * t, s = sinhl(x), r = sqrtl(1 + s * s);
    long double d = 1 + b * s * s;
    return MK(b * r * s / d, t / d);
}

LC csinl(LC z) {
    LC w = csinhl(MK(-__imag__ z, __real__ z));
    return MK(__imag__ w, -__real__ w);
}

LC ccosl(LC z) { return ccoshl(MK(-__imag__ z, __real__ z)); }

LC ctanl(LC z) {
    LC w = ctanhl(MK(-__imag__ z, __real__ z));
    return MK(__imag__ w, -__real__ w);
}

static void hull(long double x, long double y, int acos_, long double *re,
                 long double *im) {
    long double r = hypotl(x + 1, y), s = hypotl(x - 1, y);
    long double a = (r + s) / 2, b = x / a, y2 = y * y;
    if (b <= 0.6417L) {
        *re = acos_ ? acosl(b) : asinl(b);
    } else {
        long double q;
        if (x <= 1) {
            q = sqrtl((a + x) / 2 * (y2 / (r + x + 1) + (s + (1 - x))));
        } else {
            q = y *
                sqrtl(((a + x) / (r + x + 1) + (a + x) / (s + (x - 1))) / 2);
        }
        *re = acos_ ? __x87_fpatan(q, x) : __x87_fpatan(x, q);
    }
    if (a <= 1.5L) {
        long double am1 = x < 1 ? (y2 / (r + (x + 1)) + y2 / (s + (1 - x))) / 2
                                : (y2 / (r + (x + 1)) + (s + (x - 1))) / 2;
        *im = log1pl(am1 + sqrtl(am1 * (a + 1)));
    } else if (a > 0x1p34L) {
        *im = logl(a) + LN2_L;
    } else {
        *im = logl(a + sqrtl(a * a - 1));
    }
}

LC casinhl(LC z) {
    long double x = __real__ z, y = __imag__ z, ax = fabsl(x), ay = fabsl(y),
                re, im;
    if (isnan(x) || isnan(y)) {
        if (isinf(x)) {
            return MK(x, y);
        }
        if (isinf(y)) {
            return MK(ay, x);
        }
        return MK(x + y, y == 0 ? y : x + y);
    }
    if (isinf(ax) || isinf(ay)) {
        re = INFINITY;
        im = isinf(ax) ? (isinf(ay) ? PIO4_L : 0) : PIO2_L;
    } else if (ax < 0x1p-40L && ay < 0x1p-40L) {
        return z;
    } else if (ay > 0x1p8000L || ax > 0x1p8000L) {
        LC w = clogl(MK(ax, ay));
        re = __real__ w + LN2_L;
        im = __imag__ w;
    } else {
        hull(ay, ax, 0, &im, &re);
    }
    return MK(copysignl(re, x), copysignl(im, y));
}

LC casinl(LC z) {
    LC w = casinhl(MK(-__imag__ z, __real__ z));
    return MK(__imag__ w, -__real__ w);
}

LC cacosl(LC z) {
    long double x = __real__ z, y = __imag__ z, ax = fabsl(x), ay = fabsl(y),
                re, im;
    if (isnan(x) || isnan(y)) {
        if (isinf(x)) {
            return MK(y, -x);
        }
        if (isinf(y)) {
            return MK(x, -y);
        }
        if (x == 0) {
            return MK(PIO2_L, y);
        }
        return MK(x + y, x + y);
    }
    if (isinf(ax) || isinf(ay)) {
        re = isinf(ay) ? (isinf(ax) ? PIO4_L : PIO2_L) : 0;
        im = INFINITY;
    } else if (ax < 0x1p-40L && ay < 0x1p-40L) {
        re = PIO2_L - ax;
        im = ay;
    } else if (ay > 0x1p8000L || ax > 0x1p8000L) {
        LC w = clogl(MK(ax, ay));
        re = __imag__ w;
        im = __real__ w + LN2_L;
    } else {
        hull(ax, ay, 1, &re, &im);
    }
    if (signbit(x)) {
        re = PI_L - re;
    }
    return MK(re, signbit(y) ? im : -im);
}

LC cacoshl(LC z) {
    LC w = cacosl(z);
    long double u = __real__ w, v = __imag__ w, y = __imag__ z;
    if (isnan(u) && isnan(v)) {
        return MK(isinf(y) ? INFINITY : v, u);
    }
    if (isnan(u)) {
        return MK(fabsl(v), u);
    }
    return MK(fabsl(v), copysignl(u, y));
}

LC catanhl(LC z) {
    long double x = __real__ z, y = __imag__ z, ax = fabsl(x), ay = fabsl(y),
                re, im;
    if (isnan(x) || isnan(y)) {
        if (isinf(x)) {
            return MK(copysignl(0, x), y);
        }
        if (isinf(y)) {
            return MK(copysignl(0, x), copysignl(PIO2_L, y));
        }
        if (x == 0) {
            return MK(x, y);
        }
        return MK(x + y, x + y);
    }
    if (isinf(ax) || isinf(ay) || ax > 0x1p8000L || ay > 0x1p8000L) {
        long double h = hypotl(ax, ay);
        re = isinf(h) ? 0 : ax / h / h;
        im = PIO2_L;
    } else if (ax == 1 && ay == 0) {
        re = __polel(0);
        im = 0;
    } else if (ax < 0x1p-40L && ay < 0x1p-40L) {
        return z;
    } else {
        long double d = (1 - ax) * (1 - ax) + ay * ay;
        re = log1pl(4 * ax / d) / 4;
        im = __x87_fpatan(2 * ay, (1 - ax) * (1 + ax) - ay * ay) / 2;
    }
    return MK(copysignl(re, x), copysignl(im, y));
}

LC catanl(LC z) {
    LC w = catanhl(MK(-__imag__ z, __real__ z));
    return MK(__imag__ w, -__real__ w);
}

#define WRAP(name)                                                             \
    double _Complex name(double _Complex z) {                                  \
        LC w = name##l(z);                                                     \
        return __builtin_complex(__tod(__real__ w), __tod(__imag__ w));        \
    }                                                                          \
    float _Complex name##f(float _Complex z) {                                 \
        LC w = name##l(z);                                                     \
        return __builtin_complex(__tof(__real__ w), __tof(__imag__ w));        \
    }

WRAP(cacos)
WRAP(cacosh)
WRAP(casin)
WRAP(casinh)
WRAP(catan)
WRAP(catanh)
WRAP(ccos)
WRAP(ccosh)
WRAP(cexp)
WRAP(clog)
WRAP(csin)
WRAP(csinh)
WRAP(csqrt)
WRAP(ctan)
WRAP(ctanh)

double _Complex cpow(double _Complex z, double _Complex w) {
    LC r = cpowl(z, w);
    return __builtin_complex(__tod(__real__ r), __tod(__imag__ r));
}

float _Complex cpowf(float _Complex z, float _Complex w) {
    LC r = cpowl(z, w);
    return __builtin_complex(__tof(__real__ r), __tof(__imag__ r));
}

double _Complex conj(double _Complex z) {
    return __builtin_complex(__real__ z, -__imag__ z);
}
float _Complex conjf(float _Complex z) {
    return __builtin_complex(__real__ z, -__imag__ z);
}

double _Complex cproj(double _Complex z) {
    if (isinf(__real__ z) || isinf(__imag__ z)) {
        return __builtin_complex((double)INFINITY, copysign(0.0, __imag__ z));
    }
    return z;
}

float _Complex cprojf(float _Complex z) {
    if (isinf(__real__ z) || isinf(__imag__ z)) {
        return __builtin_complex(INFINITY, copysignf(0.0f, __imag__ z));
    }
    return z;
}

double cabs(double _Complex z) { return hypot(__real__ z, __imag__ z); }
float cabsf(float _Complex z) { return hypotf(__real__ z, __imag__ z); }
double carg(double _Complex z) { return atan2(__imag__ z, __real__ z); }
float cargf(float _Complex z) { return atan2f(__imag__ z, __real__ z); }
double creal(double _Complex z) { return __real__ z; }
float crealf(float _Complex z) { return __real__ z; }
double cimag(double _Complex z) { return __imag__ z; }
float cimagf(float _Complex z) { return __imag__ z; }
