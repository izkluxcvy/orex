#include <errno.h>
#include <fenv.h>
#include <float.h>
#include <math.h>
#include <stdio.h>

static void flags(const char *what) {
    printf("%-22s flags:%s%s%s%s%s\n", what,
           fetestexcept(FE_INVALID) ? " invalid" : "",
           fetestexcept(FE_DIVBYZERO) ? " divbyzero" : "",
           fetestexcept(FE_OVERFLOW) ? " overflow" : "",
           fetestexcept(FE_UNDERFLOW) ? " underflow" : "",
           fetestexcept(FE_INEXACT) ? " inexact" : "");
    feclearexcept(FE_ALL_EXCEPT);
}

int main() {
    volatile double zero = 0, one = 1, tenth = 0.1, big = DBL_MAX,
                    small = DBL_MIN, h = 2.5;
    const int modes[] = {FE_TONEAREST, FE_DOWNWARD, FE_UPWARD, FE_TOWARDZERO};
    const char *names[] = {"nearest", "downward", "upward", "towardzero"};
    for (int i = 0; i < 4; i++) {
        fesetround(modes[i]);
        printf("%-12s rint(2.5) %g, rint(-2.5) %g, 1/3 %.17g\n", names[i],
               rint(h), rint(-h), one / 3);
    }
    fesetround(FE_TONEAREST);
    feclearexcept(FE_ALL_EXCEPT);

    volatile double r = one / zero;
    flags("1/0");
    r = big * 2;
    flags("DBL_MAX * 2");
    r = small / 3;
    flags("DBL_MIN / 3");
    errno = 0;
    r = sqrt(-one);
    printf("sqrt(-1) = %g, errno %s; ", r, errno == EDOM ? "EDOM" : "0");
    flags("");
    r = nearbyint(h);
    flags("nearbyint(2.5)");
    r = rint(h);
    flags("rint(2.5)");

    printf("0.1*10-1 = %g, fma(0.1, 10, -1) = %g\n", tenth * 10 - 1,
           fma(tenth, 10, -1));
    printf("nextafter(1, 2) - 1 = %g (DBL_EPSILON %g)\n", nextafter(1, 2) - 1,
           DBL_EPSILON);
    int e;
    double m = frexp(48, &e);
    printf("48 = %g * 2^%d\n, ilogb %d, scalbn(1, -1074) = %g\n", m, e,
           ilogb(48), scalbn(1, -1074));
    int q;
    double rq = remquo(10, 3, &q);
    printf("fmod(-7, 3) %g, remainder(7, 2) %g, remquo(10, 3) %g q %d\n",
           fmod(-7, 3), remainder(7, 2), rq, q);
    printf("floor %g ceil %g trunc %g round %g lround %ld\n", floor(-1.5),
           ceil(-1.5), trunc(-1.5), round(-1.5), lround(2.5));
    printf("fmax(NAN, 1) %g, copysign(3, -0.0) %g, signbit(-0.0) %d\n",
           fmax(NAN, 1), copysign(3, -0.0), !!signbit(-0.0));
    return 0;
}
