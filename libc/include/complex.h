#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define complex    _Complex
#define _Complex_I (__extension__ 1.0iF)
#define I          _Complex_I

#define CMPLX(x, y)  __builtin_complex((double)(x), (double)(y))
#define CMPLXF(x, y) __builtin_complex((float)(x), (float)(y))
#define CMPLXL(x, y) __builtin_complex((long double)(x), (long double)(y))

#define __CPLX1(name)                                                          \
    double _Complex name(double _Complex z);                                   \
    float _Complex name##f(float _Complex z);                                  \
    long double _Complex name##l(long double _Complex z)

__CPLX1(cacos);
__CPLX1(cacosh);
__CPLX1(casin);
__CPLX1(casinh);
__CPLX1(catan);
__CPLX1(catanh);
__CPLX1(ccos);
__CPLX1(ccosh);
__CPLX1(cexp);
__CPLX1(clog);
__CPLX1(conj);
__CPLX1(cproj);
__CPLX1(csin);
__CPLX1(csinh);
__CPLX1(csqrt);
__CPLX1(ctan);
__CPLX1(ctanh);

#undef __CPLX1

double cabs(double _Complex z);
float cabsf(float _Complex z);
long double cabsl(long double _Complex z);
double carg(double _Complex z);
float cargf(float _Complex z);
long double cargl(long double _Complex z);
double cimag(double _Complex z);
float cimagf(float _Complex z);
long double cimagl(long double _Complex z);
double creal(double _Complex z);
float crealf(float _Complex z);
long double creall(long double _Complex z);

double _Complex cpow(double _Complex z, double _Complex w);
float _Complex cpowf(float _Complex z, float _Complex w);
long double _Complex cpowl(long double _Complex z, long double _Complex w);

#ifdef __cplusplus
}
#endif
