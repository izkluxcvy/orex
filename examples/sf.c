#include <complex.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void show(const char *what, double complex z) {
    printf("%-16s %.17g %+.17gi\n", what, creal(z), cimag(z));
}

int main(int argc, char **argv) {
    volatile double half = 0.5, one = 1, two = 2;
    printf("tgamma(5) %g, tgamma(0.5)^2 %.17g, tgamma(-1.5) %.17g\n",
           tgamma(5 * one), tgamma(half) * tgamma(half), tgamma(-3 * half));
    printf("lgamma(100) %.17g, erf(1) %.17g, erfc(10) %.17g\n",
           lgamma(100 * one), erf(one), erfc(10 * one));
    printf("j0(2.404825557695773) %.3g, y0(1) %.17g, jn(5, 10) %.17g\n",
           j0(2.404825557695773 * one), y0(one), jn(5, 10 * one));
    double complex i = I * one;
    show("cexp(i pi) + 1", cexp(i * M_PI) + 1);
    show("csqrt(-4)", csqrt(-4 * one + 0 * i));
    show("clog(-1)", clog(-one + 0 * i));
    show("cpow(i, i)", cpow(i, i));
    show("(1+2i)(3-4i)", (1 + 2 * i) * (3 - 4 * i));
    show("(1+2i)/(3-4i)", (1 + 2 * i) / (3 - 4 * i));
    show("casin(2)", casin(two + 0 * i));
    if (argc > 1) {
        int n = atoi(argv[1]);
        srand48(2);
        for (int k = 0; k < n; k++) {
            double x = drand48() * 60 - 10, y = drand48() * 8 - 4;
            printf("%a %a %a %a %a %a %a %a\n", x, y, tgamma(x), lgamma(x),
                   erf(y), erfc(y), j0(fabs(x)), y1(fabs(x)));
        }
    }
    return 0;
}
