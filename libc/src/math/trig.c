#include <math.h>
#include <stdint.h>

#include "libm.h"

extern const uint64_t __two_over_pi[];

typedef unsigned __int128 u128;

static uint64_t pbits(int i) {
    int w = (i - 1) / 64, s = (i - 1) % 64;
    return s ? __two_over_pi[w] << s | __two_over_pi[w + 1] >> (64 - s)
             : __two_over_pi[w];
}

static uint64_t field(const uint64_t r[5], int p) {
    uint64_t v = 0;
    for (int b = 0; b < 64; b++) {
        int q = p - b;
        if (q >= 0 && q < 320 && (r[q / 64] >> (q % 64) & 1)) {
            v |= 1ULL << (63 - b);
        }
    }
    return v;
}

static int bit(const uint64_t r[5], int q) {
    return q >= 0 && q < 320 && (r[q / 64] >> (q % 64) & 1);
}

int __rem_pio2l(long double x, long double *hi, long double *lo) {
    union ldshape u = {x};
    int e = (u.i.se & 0x7fff) - 16383;
    uint64_t m = u.i.m;
    int i0 = e - 64 > 1 ? e - 64 : 1;

    uint64_t w[4], r[5] = {0};
    for (int k = 0; k < 4; k++) {
        w[k] = pbits(i0 + 64 * (3 - k));
    }
    uint64_t carry = 0;
    for (int k = 0; k < 4; k++) {
        u128 p = (u128)m * w[k] + carry;
        r[k] = (uint64_t)p;
        carry = (uint64_t)(p >> 64);
    }
    r[4] = carry;

    int fb = i0 + 255 + 63 - e;
    int n = bit(r, fb + 1) << 1 | bit(r, fb);
    for (int q = fb; q < 320; q++) {
        r[q / 64] &= ~(1ULL << (q % 64));
    }
    int neg = 0;
    if (bit(r, fb - 1)) {
        n++;
        neg = 1;
        uint64_t c = 1;
        for (int k = 0; k < 5; k++) {
            r[k] = ~r[k] + c;
            c = c && !r[k];
        }
        for (int q = fb; q < 320; q++) {
            r[q / 64] &= ~(1ULL << (q % 64));
        }
    }
    int t = fb - 1;
    while (t >= 0 && !bit(r, t)) {
        t--;
    }
    if (t < 0) {
        *hi = *lo = 0;
        return (u.i.se & 0x8000 ? -n : n) & 3;
    }

    uint64_t fh = field(r, t), fl = field(r, t - 64);
    uint64_t mh = 0xc90fdaa22168c234ULL, ml = 0xc4c6628b80dc1cd1ULL;
    u128 a = (u128)fl * ml, b = (u128)fl * mh, c = (u128)fh * ml,
         d = (u128)fh * mh;
    u128 mid = (a >> 64) + (uint64_t)b + (uint64_t)c;
    u128 top = d + (b >> 64) + (c >> 64) + (mid >> 64);
    uint64_t low = (uint64_t)mid;
    int sc = t - 127 - fb - 127 + 128;
    if (!(top >> 127)) {
        top = top << 1 | low >> 63;
        sc--;
    }
    long double h = scalbnl((long double)(uint64_t)(top >> 64), sc + 64);
    long double l = scalbnl((long double)(uint64_t)top, sc);
    if (neg != !!(u.i.se & 0x8000)) {
        h = -h;
        l = -l;
    }
    *hi = h;
    *lo = l;
    return (u.i.se & 0x8000 ? -n : n) & 3;
}

static const long double sc[] = {
    -0x1.5555555555555556p-3L,  0x1.1111111111111112p-7L,
    -0x1.a01a01a01a01a01ap-13L, 0x1.71de3a556c7338fap-19L,
    -0x1.ae64567f544e38fep-26L, 0x1.6124613a86d097cap-33L,
    -0x1.ae7f3e733b81f11ep-41L, 0x1.952c77030ad4a6b2p-49L,
    -0x1.2f49b4681415724cp-57L, 0x1.71b8ef6dcf5718bep-66L,
    -0x1.761b413163819d98p-75L,
};
static const long double cc[] = {
    -0x1.0000000000000000p-1L,  0x1.5555555555555556p-5L,
    -0x1.6c16c16c16c16c16p-10L, 0x1.a01a01a01a01a01ap-16L,
    -0x1.27e4fb7789f5c72ep-22L, 0x1.1eed8eff8d897b54p-29L,
    -0x1.93974a8c07c9d20cp-37L, 0x1.ae7f3e733b81f11ep-45L,
    -0x1.6827863b97d977bcp-53L, 0x1.e542ba402022507ap-62L,
    -0x1.0ce396db7f852946p-70L, 0x1.f2cf01972f577ccap-80L,
};

static long double psin(long double r) {
    long double z = r * r, s = 0;
    for (int k = sizeof sc / sizeof sc[0] - 1; k >= 0; k--) {
        s = s * z + sc[k];
    }
    return r + r * z * s;
}

static long double pcos(long double r) {
    long double z = r * r, s = 0;
    for (int k = sizeof cc / sizeof cc[0] - 1; k >= 1; k--) {
        s = s * z + cc[k];
    }
    long double hz = z / 2, h = 1 - hz;
    return h + (((1 - h) - hz) + z * z * s);
}

#define PIO4 0.785398163397448309615660845819875721L

static long double ksin(long double h, long double l) {
    return psin(h) + l * (1 - h * h / 2);
}
static long double kcos(long double h, long double l) {
    return pcos(h) - l * h;
}

long double sinl(long double x) {
    if (!isfinite(x)) {
        return isnan(x) ? x + x : __edoml(x - x);
    }
    if (fabsl(x) <= PIO4) {
        return psin(x);
    }
    long double h, l;
    switch (__rem_pio2l(x, &h, &l)) {
    case 0:
        return ksin(h, l);
    case 1:
        return kcos(h, l);
    case 2:
        return -ksin(h, l);
    default:
        return -kcos(h, l);
    }
}

long double cosl(long double x) {
    if (!isfinite(x)) {
        return isnan(x) ? x + x : __edoml(x - x);
    }
    if (fabsl(x) <= PIO4) {
        return pcos(x);
    }
    long double h, l;
    switch (__rem_pio2l(x, &h, &l)) {
    case 0:
        return kcos(h, l);
    case 1:
        return -ksin(h, l);
    case 2:
        return -kcos(h, l);
    default:
        return ksin(h, l);
    }
}

long double tanl(long double x) {
    if (!isfinite(x)) {
        return isnan(x) ? x + x : __edoml(x - x);
    }
    if (fabsl(x) < 0x1p-33L) {
        return x;
    }
    long double h = x, l = 0;
    int n = fabsl(x) <= PIO4 ? 0 : __rem_pio2l(x, &h, &l);
    long double s = ksin(h, l), c = kcos(h, l);
    return n & 1 ? -c / s : s / c;
}

void __sincosl(long double x, long double *s, long double *c) {
    if (!isfinite(x) || fabsl(x) <= PIO4) {
        *s = sinl(x);
        *c = cosl(x);
        return;
    }
    long double h, l, sn, cs;
    int n = __rem_pio2l(x, &h, &l);
    sn = ksin(h, l);
    cs = kcos(h, l);
    switch (n) {
    case 0:
        *s = sn, *c = cs;
        break;
    case 1:
        *s = cs, *c = -sn;
        break;
    case 2:
        *s = -sn, *c = -cs;
        break;
    default:
        *s = -cs, *c = sn;
        break;
    }
}

double sin(double x) { return __tod(sinl(x)); }
float sinf(float x) { return __tof(sinl(x)); }
double cos(double x) { return __tod(cosl(x)); }
float cosf(float x) { return __tof(cosl(x)); }
double tan(double x) { return __tod(tanl(x)); }
float tanf(float x) { return __tof(tanl(x)); }

long double atanl(long double x) { return __x87_fpatan(x, 1.0L); }
long double atan2l(long double y, long double x) { return __x87_fpatan(y, x); }

long double asinl(long double x) {
    if (isnan(x)) {
        return x + x;
    }
    if (fabsl(x) > 1) {
        return __edoml((x - x) / (x - x));
    }
    return __x87_fpatan(x, sqrtl((1 - x) * (1 + x)));
}

long double acosl(long double x) {
    if (isnan(x)) {
        return x + x;
    }
    if (fabsl(x) > 1) {
        return __edoml((x - x) / (x - x));
    }
    return __x87_fpatan(sqrtl((1 - x) * (1 + x)), x);
}

double atan(double x) { return __tod(atanl(x)); }
float atanf(float x) { return __tof(atanl(x)); }
double asin(double x) { return __tod(asinl(x)); }
float asinf(float x) { return __tof(asinl(x)); }
double acos(double x) { return __tod(acosl(x)); }
float acosf(float x) { return __tof(acosl(x)); }

double atan2(double y, double x) {
    double r = __tod(atan2l(y, x));
    if (r == 0 && y != 0 && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}

float atan2f(float y, float x) {
    float r = __tof(atan2l(y, x));
    if (r == 0 && y != 0 && isfinite(x)) {
        errno = ERANGE;
    }
    return r;
}
