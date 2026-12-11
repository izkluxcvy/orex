#include <math.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char *argv[]) {
    volatile double one = 1, big = 1e22, tiny = 1e-10;
    printf("exp(1) = %.17g\n", exp(one));
    printf("log(10) = %.17g\n", log(10 * one));
    printf("pow(2, 0.5) = %.17g\n", pow(2, 0.5 * one));
    printf("atan2(0, -1) = %.17g\n", atan2(0 * one, -one));
    printf("sin(1e22) = %.17g\n", sin(big));
    printf("cos(pi/2) = %.17g\n", cos(M_PI_2 * one));
    printf("tan(pi/2) = %.17g\n", tan(M_PI_2 * one));
    printf("expm1(1e-10) = %.17g\n", expm1(tiny));
    printf("exp(1e-10)-1 = %.17g\n", exp(tiny) - 1);
    printf("log1p(1e-10) = %.17g\n", log1p(tiny));
    printf("log(1+1e-10) = %.17g\n", log(1 + tiny));
    printf("cbrt(27) = %.17g\n", cbrt(27 * one));
    printf("hypot(3e300, 4e300) = %g\n", hypot(3e300, 4e300));
    printf("sinh(1) = %.17g\n", sinh(one));
    printf("atanh(0.5) = %.17g\n", atanh(0.5 * one));
    if (argc > 1) {
        int n = atoi(argv[1]);
        srand48(1);
        for (int i = 0; i < n; i++) {
            double x = (drand48() - 0.5) * pow(10, 12 * drand48() - 6);
            double y = drand48() * 4;
            printf("%a %a %a %a %a %a %a %a %a %a %a %a %a\n", x, y,
                   exp(x / 1000), log(fabs(x)), sin(x), cos(x), tan(x), atan(x),
                   pow(fabs(x), y), sinh(x / 1000), tanh(x), cbrt(x),
                   log1p(fabs(x)));
        }
    }
    return 0;
}
