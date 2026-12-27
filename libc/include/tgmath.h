#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#include <complex.h>
#include <math.h>

#define __tg_r(x)                                                              \
    _Generic((x),                                                              \
        float: 0.0f,                                                           \
        float _Complex: 0.0f,                                                  \
        long double: 0.0L,                                                     \
        long double _Complex: 0.0L,                                            \
        default: 0.0)
#define __tg_z(x)                                                              \
    _Generic((x),                                                              \
        float _Complex: (float _Complex)0,                                     \
        double _Complex: (float _Complex)0,                                    \
        long double _Complex: (float _Complex)0,                               \
        default: 0.0f)

#define __tg_real(t, F, ...)                                                   \
    _Generic((t), float: F##f, long double: F##l, default: F)(__VA_ARGS__)
#define __tg_both(t, F, C, ...)                                                \
    _Generic((t),                                                              \
        float: F##f,                                                           \
        long double: F##l,                                                     \
        float _Complex: C##f,                                                  \
        double _Complex: C,                                                    \
        long double _Complex: C##l,                                            \
        default: F)(__VA_ARGS__)

#define __tg1(x)       (__tg_r(x) + __tg_z(x))
#define __tg2(x, y)    (__tg_r(x) + __tg_r(y) + __tg_z(x) + __tg_z(y))
#define __tg3(x, y, z) (__tg_r(x) + __tg_r(y) + __tg_r(z))

#define cbrt(x)          __tg_real(__tg_r(x), cbrt, x)
#define ceil(x)          __tg_real(__tg_r(x), ceil, x)
#define erf(x)           __tg_real(__tg_r(x), erf, x)
#define erfc(x)          __tg_real(__tg_r(x), erfc, x)
#define exp2(x)          __tg_real(__tg_r(x), exp2, x)
#define expm1(x)         __tg_real(__tg_r(x), expm1, x)
#define floor(x)         __tg_real(__tg_r(x), floor, x)
#define lgamma(x)        __tg_real(__tg_r(x), lgamma, x)
#define llrint(x)        __tg_real(__tg_r(x), llrint, x)
#define llround(x)       __tg_real(__tg_r(x), llround, x)
#define log10(x)         __tg_real(__tg_r(x), log10, x)
#define log1p(x)         __tg_real(__tg_r(x), log1p, x)
#define log2(x)          __tg_real(__tg_r(x), log2, x)
#define logb(x)          __tg_real(__tg_r(x), logb, x)
#define lrint(x)         __tg_real(__tg_r(x), lrint, x)
#define lround(x)        __tg_real(__tg_r(x), lround, x)
#define nearbyint(x)     __tg_real(__tg_r(x), nearbyint, x)
#define rint(x)          __tg_real(__tg_r(x), rint, x)
#define round(x)         __tg_real(__tg_r(x), round, x)
#define tgamma(x)        __tg_real(__tg_r(x), tgamma, x)
#define trunc(x)         __tg_real(__tg_r(x), trunc, x)
#define ilogb(x)         __tg_real(__tg_r(x), ilogb, x)
#define atan2(x, y)      __tg_real(__tg_r(x) + __tg_r(y), atan2, x, y)
#define copysign(x, y)   __tg_real(__tg_r(x) + __tg_r(y), copysign, x, y)
#define fdim(x, y)       __tg_real(__tg_r(x) + __tg_r(y), fdim, x, y)
#define fmax(x, y)       __tg_real(__tg_r(x) + __tg_r(y), fmax, x, y)
#define fmin(x, y)       __tg_real(__tg_r(x) + __tg_r(y), fmin, x, y)
#define fmod(x, y)       __tg_real(__tg_r(x) + __tg_r(y), fmod, x, y)
#define hypot(x, y)      __tg_real(__tg_r(x) + __tg_r(y), hypot, x, y)
#define nextafter(x, y)  __tg_real(__tg_r(x) + __tg_r(y), nextafter, x, y)
#define remainder(x, y)  __tg_real(__tg_r(x) + __tg_r(y), remainder, x, y)
#define fma(x, y, z)     __tg_real(__tg3(x, y, z), fma, x, y, z)
#define frexp(x, e)      __tg_real(__tg_r(x), frexp, x, e)
#define ldexp(x, e)      __tg_real(__tg_r(x), ldexp, x, e)
#define scalbn(x, e)     __tg_real(__tg_r(x), scalbn, x, e)
#define scalbln(x, e)    __tg_real(__tg_r(x), scalbln, x, e)
#define nexttoward(x, y) __tg_real(__tg_r(x), nexttoward, x, y)
#define remquo(x, y, q)  __tg_real(__tg_r(x) + __tg_r(y), remquo, x, y, q)
#define acos(x)          __tg_both(__tg1(x), acos, cacos, x)
#define asin(x)          __tg_both(__tg1(x), asin, casin, x)
#define atan(x)          __tg_both(__tg1(x), atan, catan, x)
#define acosh(x)         __tg_both(__tg1(x), acosh, cacosh, x)
#define asinh(x)         __tg_both(__tg1(x), asinh, casinh, x)
#define atanh(x)         __tg_both(__tg1(x), atanh, catanh, x)
#define cos(x)           __tg_both(__tg1(x), cos, ccos, x)
#define sin(x)           __tg_both(__tg1(x), sin, csin, x)
#define tan(x)           __tg_both(__tg1(x), tan, ctan, x)
#define cosh(x)          __tg_both(__tg1(x), cosh, ccosh, x)
#define sinh(x)          __tg_both(__tg1(x), sinh, csinh, x)
#define tanh(x)          __tg_both(__tg1(x), tanh, ctanh, x)
#define exp(x)           __tg_both(__tg1(x), exp, cexp, x)
#define log(x)           __tg_both(__tg1(x), log, clog, x)
#define sqrt(x)          __tg_both(__tg1(x), sqrt, csqrt, x)
#define fabs(x)          __tg_both(__tg1(x), fabs, cabs, x)
#define pow(x, y)        __tg_both(__tg2(x, y), pow, cpow, x, y)
#define carg(x)          __tg_real(__tg_r(x), carg, x)
#define cimag(x)         __tg_real(__tg_r(x), cimag, x)
#define conj(x)          __tg_real(__tg_r(x), conj, x)
#define cproj(x)         __tg_real(__tg_r(x), cproj, x)
#define creal(x)         __tg_real(__tg_r(x), creal, x)

#ifdef __cplusplus
}
#endif
