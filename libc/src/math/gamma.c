#include <float.h>
#include <math.h>

#include "libm.h"

int signgam;

static const long double zc[] = {
    0x1.a51a6625307d3230p-1L, -0x1.9a4d55beab2d6f5ap-2L,
    0x1.151322ac7d84836cp-2L, -0x1.a8b9c17aa614925ep-3L,
    0x1.5b40cb100c30614ap-3L, -0x1.2703a1dcea3ae58cp-3L,
    0x1.010b36af86396e8cp-3L, -0x1.c806706d57db455ap-4L,
    0x1.9a01e385d5f8f302p-4L, -0x1.748c33114c6d60f6p-4L,
    0x1.556ad63243bc4058p-4L, -0x1.3b1d971fc5984c34p-4L,
    0x1.2496df8320c5f73ep-4L, -0x1.11133476e7fe03bap-4L,
    0x1.00010064cdeb22f0p-4L, -0x1.e1e2d311e8abc9ccp-5L,
    0x1.c71ce3a20b418906p-5L, -0x1.af28a1b5688a05d2p-5L,
    0x1.9999b3352d5ba0a4p-5L, -0x1.86186db77bfbf5b8p-5L,
    0x1.745d1d1778df9102p-5L, -0x1.642c88591b66cbbep-5L,
    0x1.555556aaafdcd552p-5L, -0x1.47ae151eb9fb7740p-5L,
    0x1.3b13b189d925e7d2p-5L, -0x1.2f684c00002bc416p-5L,
    0x1.24924936db7bc7cap-5L, -0x1.1a7b961a7b9a987cp-5L,
    0x1.111111155556cab6p-5L, -0x1.08421086318cdb8ap-5L,
    0x1.00000001000026e4p-5L, -0x1.f07c1f08ba2ea4c6p-6L,
    0x1.e1e1e1e25a5a627cp-6L, -0x1.d41d41d457c57efap-6L,
    0x1.c71c71c738e38f14p-6L, -0x1.bacf914c298375e6p-6L,
    0x1.af286bca21af2882p-6L, -0x1.a41a41a41d89d8a6p-6L,
    0x1.999999999b333336p-6L, -0x1.8f9c18f9c2576a26p-6L,
    0x1.8618618618c30c32p-6L, -0x1.7d05f417d08ee23cp-6L,
    0x1.745d1745d18ba2e8p-6L, -0x1.6c16c16c16ccccccp-6L,
    0x1.642c8590b21bd37ap-6L, -0x1.5c9882b931082b94p-6L,
    0x1.555555555556aaaap-6L, -0x1.4e5e0a72f0543eb2p-6L,
    0x1.47ae147ae1480000p-6L, -0x1.414141414141696ap-6L,
    0x1.3b13b13b13b14ec4p-6L, -0x1.3521cfb2b78c1cfcp-6L,
    0x1.2f684bda12f6897cp-6L, -0x1.29e4129e4129e666p-6L,
    0x1.24924924924925b6p-6L, -0x1.1f7047dc11f7050ep-6L,
    0x1.1a7b9611a7b96162p-6L, -0x1.15b1e5f75270d068p-6L,
    0x1.1111111111111122p-6L, -0x1.0c9714fbcda3ac1ap-6L,
    0x1.0842108421084214p-6L, -0x1.0410410410410412p-6L,
    0x1.0000000000000002p-6L, -0x1.f81f81f81f81f820p-7L,
    0x1.f07c1f07c1f07c20p-7L, -0x1.e9131abf0b7672a0p-7L,
    0x1.e1e1e1e1e1e1e1e2p-7L, -0x1.dae6076b981dae60p-7L,
    0x1.d41d41d41d41d41ep-7L, -0x1.cd85689039b0ad12p-7L,
    0x1.c71c71c71c71c71cp-7L, -0x1.c0e070381c0e0704p-7L,
};

static const long double st[] = {
    0x1.5555555555555556p-4L,  -0x1.6c16c16c16c16c16p-9L,
    0x1.a01a01a01a01a01ap-11L, -0x1.3813813813813814p-11L,
    0x1.b951e2b18ff23570p-11L, -0x1.f6ab0d9993c7c820p-10L,
    0x1.a41a41a41a41a41ap-8L,  -0x1.e4286cb0f5397dc2p-6L,
    0x1.6fe96381e067ffa2p-3L,  -0x1.6476701181f39edcp+0L,
    0x1.ace44322ce005a74p+3L,  -0x1.39b2525cccc1aab6p+7L,
    0x1.12234e81b4e81b4ep+11L,
};
#define EULER       0x1.2788cfc6fb618f4ap-1L
#define HALF_LN2PI  0x1.d67f1c864beb4a6ap-1L
#define PI_L        0x1.921fb54442d1846ap+1L
#define RSQRTPI     0x1.20dd750429b6d11ap-1L
#define TWO_RSQRTPI 0x1.20dd750429b6d11ap+0L
#define TWO_OVER_PI 0x1.45f306dc9c882a54p-1L
#define SQRT1_2     0x1.6a09e667f3bcc908p-1L

#define NZC (sizeof zc / sizeof zc[0])

static long double lg1(long double e) {
    if (e == 0) {
        return 0;
    }
    long double s = 0;
    for (int k = NZC - 1; k >= 0; k--) {
        s = s * e + zc[k];
    }
    return e * (e * s - EULER);
}

static long double sin_pi(long double x) {
    long double r = fmodl(x, 2), s = 1;
    if (r < 0) {
        r = -r;
        s = -1;
    }
    if (r >= 1) {
        r -= 1;
        s = -s;
    }
    if (r > 0.5L) {
        r = 1 - r;
    }
    return s * sinl(PI_L * r);
}

static long double stirling(long double x) {
    long double l = logl(x);
    if (x > 0x1p64L) {
        return x * (l - 1);
    }
    long double z = 1 / (x * x), s = 0;
    for (int k = sizeof st / sizeof st[0] - 1; k >= 0; k--) {
        s = s * z + st[k];
    }
    return (x - 0.5L) * l - x + HALF_LN2PI + s / x;
}

static long double lgpos(long double x) {
    if (x < 0.5L) {
        return lg1(x) - logl(x);
    }
    if (x < 1.5L) {
        return lg1(x - 1);
    }
    if (x < 2.5L) {
        return log1pl(x - 2) + lg1(x - 2);
    }
    if (x < 20) {
        long double p = 1;
        while (x >= 2.5L) {
            x -= 1;
            p *= x;
        }
        return logl(p) + log1pl(x - 2) + lg1(x - 2);
    }
    return stirling(x);
}

long double lgammal_r(long double x, int *sign) {
    *sign = 1;
    if (isnan(x)) {
        return x + x;
    }
    if (isinf(x)) {
        return INFINITY;
    }
    if (x == 0) {
        *sign = signbit(x) ? -1 : 1;
        return __erangel(__polel(0));
    }
    if (x > 0) {
        long double r = lgpos(x);
        if (isinf(r)) {
            errno = ERANGE;
        }
        return r;
    }
    if (truncl(x) == x) {
        return __erangel(__polel(0));
    }
    if (x > -0.5L) {
        *sign = -1;
        return lg1(x) - logl(-x);
    }

    long double s = sin_pi(x);
    *sign = s < 0 ? -1 : 1;
    long double r = logl(PI_L / fabsl(x * s)) - lgpos(-x);
    if (isinf(r)) {
        errno = ERANGE;
    }
    return r;
}

long double lgammal(long double x) { return lgammal_r(x, &signgam); }

double lgamma_r(double x, int *sign) {
    long double r = lgammal_r(x, sign);
    double v = (double)r;
    if (isinf(v) && !isinf(r)) {
        errno = ERANGE;
    }
    return v;
}

double lgamma(double x) { return lgamma_r(x, &signgam); }

float lgammaf(float x) {
    long double r = lgammal_r(x, &signgam);
    float v = (float)r;
    if (isinf(v) && !isinf(r)) {
        errno = ERANGE;
    }
    return v;
}

static long double gpos(long double x) {
    if (x < 0.5L) {
        return expl(lg1(x)) / x;
    }
    if (x < 1.5L) {
        return expl(lg1(x - 1));
    }
    if (x < 30) {
        long double p = 1;
        while (x >= 2.5L) {
            x -= 1;
            p *= x;
        }
        return p * (x - 1) * expl(lg1(x - 2));
    }
    if (x > 1756) {
        return __oflowl(0);
    }
    long double lh, ll, th, tl, eh, el;
    __log2_hl(x, &lh, &ll);
    __two_prod(x - 0.5L, lh, &th, &tl);
    tl += (x - 0.5L) * ll;
    __two_prod(x, LOG2E_H, &eh, &el);
    el += x * LOG2E_L;
    long double z = 1 / (x * x), s = 0;
    for (int k = sizeof st / sizeof st[0] - 1; k >= 0; k--) {
        s = s * z + st[k];
    }
    long double hi, lo;
    __two_sum(th, -eh, &hi, &lo);
    lo += tl - el + (HALF_LN2PI + s / x) * LOG2E_H;
    return __exp2_hl(hi, lo);
}

long double tgammal(long double x) {
    if (isnan(x)) {
        return x + x;
    }
    if (x == INFINITY) {
        return x;
    }
    if (x == 0) {
        return __erangel(__polel(signbit(x)));
    }
    if (x < 0 && truncl(x) == x) {
        return __edoml((x - x) / (x - x));
    }
    long double r;
    if (truncl(x) == x && x <= 30) {
        r = 1;
        for (int i = 2; i < (int)x; i++) {
            r *= i;
        }
    } else if (x > 0) {
        r = gpos(x);
    } else if (x > -0.5L) {
        r = expl(lg1(x)) / x;
    } else {
        long double g = gpos(-x);
        if (isinf(g)) {
            int sign;
            r = expl(lgammal_r(x, &sign));
            r *= sign;
        } else {
            r = PI_L / (-x * sin_pi(x) * g);
        }
    }
    if (isinf(r) || r == 0) {
        errno = ERANGE;
    }
    return r;
}

double tgamma(double x) {
    long double r = tgammal(x);
    double v = __tod(r);
    if ((isinf(v) && !isinf(r)) || (v == 0 && r != 0)) {
        errno = ERANGE;
    }
    return v;
}

float tgammaf(float x) {
    long double r = tgammal(x);
    float v = __tof(r);
    if ((isinf(v) && !isinf(r)) || (v == 0 && r != 0)) {
        errno = ERANGE;
    }
    return v;
}

static long double expmsq(long double x) {
    union ldshape u = {x};
    u.i.m &= 0xffffffff00000000ULL;
    long double h = u.f;
    return expl(-h * h) * expl(-(x - h) * (x + h));
}

static long double erf_series(long double x) {
    long double z = x * x, t = x, s = x;
    for (int n = 1; fabsl(t) > fabsl(s) * 0x1p-68L; n++) {
        t *= -z / n;
        s += t / (2 * n + 1);
    }
    return TWO_RSQRTPI * s;
}

static long double erfc_cf(long double x) {
    if (isinf(x)) {
        return 0;
    }
    if (x > 107) {
        return __erangel(__uflowl(0));
    }
    int n = x < 1 ? 640 : x < 1.5L ? 160 : x < 3 ? 80 : x < 5 ? 40 : 20;
    long double z = x * x, t = 0;
    for (; n > 0; n--) {
        t = -(2 * n - 1) * (2 * n) / 4.0L / (z + (4 * n + 1) / 2.0L + t);
    }
    return RSQRTPI * expmsq(x) * x / (z + 0.5L + t);
}

long double erfl(long double x) {
    if (isnan(x)) {
        return x + x;
    }
    long double a = fabsl(x);
    if (a < 0x1p-33L) {
        return x * TWO_RSQRTPI;
    }
    if (a >= 6.5L) {
        return copysignl(1 - LDBL_MIN, x);
    }
    return copysignl(a < 1 ? erf_series(a) : 1 - erfc_cf(a), x);
}

long double erfcl(long double x) {
    if (isnan(x)) {
        return x + x;
    }
    return x < 0.5L ? 1 - erfl(x) : erfc_cf(x);
}

double erf(double x) { return __tod(erfl(x)); }
float erff(float x) { return __tof(erfl(x)); }

double erfc(double x) {
    double r = __tod(erfcl(x));
    if (r == 0 && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}

float erfcf(float x) {
    float r = __tof(erfcl(x));
    if (r == 0 && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}
