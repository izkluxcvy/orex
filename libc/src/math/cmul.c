#include <math.h>

#define MUL(name, T, F)                                                        \
    T _Complex name(T a, T b, T c, T d) {                                      \
        T ac = a * c, bd = b * d, ad = a * d, bc = b * c;                      \
        T x = ac - bd, y = ad + bc;                                            \
        if (isnan(x) && isnan(y)) {                                            \
            int re = 0;                                                        \
            if (isinf(a) || isinf(b)) {                                        \
                a = copysign##F(isinf(a) ? 1 : 0, a);                          \
                b = copysign##F(isinf(b) ? 1 : 0, b);                          \
                c = isnan(c) ? copysign##F(0, c) : c;                          \
                d = isnan(d) ? copysign##F(0, d) : d;                          \
                re = 1;                                                        \
            }                                                                  \
            if (isinf(c) || isinf(d)) {                                        \
                c = copysign##F(isinf(c) ? 1 : 0, c);                          \
                d = copysign##F(isinf(d) ? 1 : 0, d);                          \
                a = isnan(a) ? copysign##F(0, a) : a;                          \
                b = isnan(b) ? copysign##F(0, b) : b;                          \
                re = 1;                                                        \
            }                                                                  \
            if (!re && (isinf(ac) || isinf(bd) || isinf(ad) || isinf(bc))) {   \
                a = isnan(a) ? copysign##F(0, a) : a;                          \
                b = isnan(b) ? copysign##F(0, b) : b;                          \
                c = isnan(c) ? copysign##F(0, c) : c;                          \
                d = isnan(d) ? copysign##F(0, d) : d;                          \
                re = 1;                                                        \
            }                                                                  \
            if (re) {                                                          \
                x = INFINITY * (a * c - b * d);                                \
                y = INFINITY * (a * d + b * c);                                \
            }                                                                  \
        }                                                                      \
        return __builtin_complex(x, y);                                        \
    }

#define DIV(name, T, F)                                                        \
    T _Complex name(T a, T b, T c, T d) {                                      \
        int e = 0;                                                             \
        T m = fmax##F(fabs##F(c), fabs##F(d));                                 \
        if (isfinite(m) && m != 0) {                                           \
            e = ilogb##F(m);                                                   \
            c = scalbn##F(c, -e);                                              \
            d = scalbn##F(d, -e);                                              \
        }                                                                      \
        T den = c * c + d * d;                                                 \
        T x = scalbn##F((a * c + b * d) / den, -e);                            \
        T y = scalbn##F((b * c - a * d) / den, -e);                            \
        if (isnan(x) && isnan(y)) {                                            \
            if (den == 0 && (!isnan(a) || !isnan(b))) {                        \
                x = copysign##F(INFINITY, c) * a;                              \
                y = copysign##F(INFINITY, c) * b;                              \
            } else if ((isinf(a) || isinf(b)) && isfinite(c) && isfinite(d)) { \
                a = copysign##F(isinf(a) ? 1 : 0, a);                          \
                b = copysign##F(isinf(b) ? 1 : 0, b);                          \
                x = INFINITY * (a * c + b * d);                                \
                y = INFINITY * (b * c - a * d);                                \
            } else if (isinf(m) && isfinite(a) && isfinite(b)) {               \
                c = copysign##F(isinf(c) ? 1 : 0, c);                          \
                d = copysign##F(isinf(d) ? 1 : 0, d);                          \
                x = 0 * (a * c + b * d);                                       \
                y = 0 * (b * c - a * d);                                       \
            }                                                                  \
        }                                                                      \
        return __builtin_complex(x, y);                                        \
    }

MUL(__mulsc3, float, f)
MUL(__muldc3, double, )
MUL(__mulxc3, long double, l)
DIV(__divsc3, float, f)
DIV(__divdc3, double, )
DIV(__divxc3, long double, l)
