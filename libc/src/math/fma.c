#include <float.h>
#include <math.h>
#include <stdint.h>

#include "libm.h"

typedef unsigned __int128 u128;

struct wide {
    u128 hi, lo;
};

static struct wide shl(struct wide a, int n) {
    if (n <= 0) {
        return a;
    }
    if (n >= 128) {
        return (struct wide){a.lo << (n - 128), 0};
    }
    return (struct wide){a.hi << n | a.lo >> (128 - n), a.lo << n};
}

static struct wide shr(struct wide a, int n, int sticky) {
    if (n <= 0) {
        return a;
    }
    struct wide r;
    int lost;
    if (n >= 256) {
        r = (struct wide){0, 0};
        lost = a.hi || a.lo;
    } else if (n >= 128) {
        r = (struct wide){0, a.hi >> (n - 128)};
        lost = a.lo || (n > 128 && a.hi << (256 - n));
    } else {
        r = (struct wide){a.hi >> n, a.lo >> n | a.hi << (128 - n)};
        lost = a.lo << (128 - n) != 0;
    }
    if (sticky) {
        r.lo |= lost;
    }
    return r;
}

static int wcmp(struct wide a, struct wide b) {
    if (a.hi != b.hi) {
        return a.hi < b.hi ? -1 : 1;
    }
    return a.lo < b.lo ? -1 : a.lo > b.lo;
}

static struct wide wadd(struct wide a, struct wide b) {
    struct wide r = {a.hi + b.hi, a.lo + b.lo};
    r.hi += r.lo < a.lo;
    return r;
}

static struct wide wsub(struct wide a, struct wide b) {
    struct wide r = {a.hi - b.hi, a.lo - b.lo};
    r.hi -= a.lo < b.lo;
    return r;
}

static int msb128(u128 v) {
    uint64_t h = (uint64_t)(v >> 64);
    return h ? 127 - __builtin_clzll(h) : 63 - __builtin_clzll((uint64_t)v);
}

static int msb(struct wide a) {
    return a.hi ? 128 + msb128(a.hi) : msb128(a.lo);
}

static uint64_t split(long double x, int *e) {
    union ldshape u = {x};
    int b = u.i.se & 0x7fff;
    *e = (b ? b : 1) - 16383 - 63;
    return u.i.m;
}

static int round_mode(void) {
    uint16_t cw;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    return (cw >> 10) & 3;
}

static long double core(long double x, long double y, long double z, int ld) {
    if (!isfinite(z) && isfinite(x) && isfinite(y)) {
        return z;
    }
    if (!isfinite(x) || !isfinite(y) || !isfinite(z) || x == 0 || y == 0) {
        return x * y + z;
    }
    int ex, ey, ez = 0;
    uint64_t mx = split(x, &ex), my = split(y, &ey), mz = 0;
    if (z != 0) {
        mz = split(z, &ez);
    }
    int sp = signbit(x) != signbit(y), sz = signbit(z) != 0;
    u128 p = (u128)mx * my;
    int ep = ex + ey;

    struct wide a = shl((struct wide){0, p}, 127), b = {0, mz};
    int base = ep - 127;
    if (mz) {
        int d = ez - base;
        if (d > 191) {
            base = ez - 191;
            b = shl(b, 191);
            int s = ep - base;
            a = s >= 0 ? shl((struct wide){0, p}, s)
                       : shr((struct wide){0, p}, -s, 1);
        } else if (d >= 0) {
            b = shl(b, d);
        } else {
            b = shr(b, -d, 1);
        }
    }
    struct wide r;
    int neg = sp;
    if (sp == sz) {
        r = wadd(a, b);
    } else if (wcmp(a, b) >= 0) {
        r = wsub(a, b);
    } else {
        r = wsub(b, a);
        neg = sz;
    }
    if (!r.hi && !r.lo) {
        return round_mode() == 1 ? -0.0L : 0.0L;
    }

    int t = msb(r);
    if (!ld) {
        if (t >= 64) {
            r = shr(r, t - 63, 1);
            base += t - 63;
        }
        long double v = scalbnl((long double)(uint64_t)r.lo, base);
        return neg ? -v : v;
    }

    int keep = 64, top = base + t;
    if (top < -16382) {
        keep = 64 - (-16382 - top);
        if (keep < 0) {
            keep = 0;
        }
    }
    int sh = t + 1 - keep;
    if (sh <= 0) {
        long double v = scalbnl((long double)(uint64_t)r.lo, base);
        return neg ? -v : v;
    }
    struct wide kept = shr(r, sh, 0);
    struct wide rest = wsub(r, shl(kept, sh));
    struct wide half = shl((struct wide){0, 1}, sh - 1);
    int c = wcmp(rest, half);
    int mode = round_mode(), up;
    int inexact = rest.hi || rest.lo;
    if (mode == 0) {
        up = c > 0 || (c == 0 && (kept.lo & 1));
    } else if (mode == 3) {
        up = 0;
    } else {
        up = inexact && ((mode == 2) != neg);
    }
    u128 k = kept.lo + up;
    long double v = k >> 64 ? 0x1p64L : (long double)(uint64_t)k;
    if (inexact) {
        volatile long double f = 1.0L;
        f += LDBL_MIN;
        (void)f;
    }
    v = scalbnl(v, base + sh);
    return neg ? -v : v;
}

double fma(double x, double y, double z) {
    double r = (double)core(x, y, z, 0);
    if (isinf(r) && isfinite(x) && isfinite(y) && isfinite(z)) {
        errno = ERANGE;
    }
    return r;
}

float fmaf(float x, float y, float z) {
    float r = (float)core(x, y, z, 0);
    if (isinf(r) && isfinite(x) && isfinite(y) && isfinite(z)) {
        errno = ERANGE;
    }
    return r;
}

long double fmal(long double x, long double y, long double z) {
    long double r = core(x, y, z, 1);
    if (isinf(r) && isfinite(x) && isfinite(y) && isfinite(z)) {
        errno = ERANGE;
    }
    return r;
}
