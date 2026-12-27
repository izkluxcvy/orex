#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <monetary.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static ssize_t vstrfmon(char *s, size_t n, const char *fmt, va_list ap) {
    if (!n) {
        errno = E2BIG;
        return -1;
    }
    struct lconv *lc = localeconv();
    size_t k = 0;
#define PUT(c)                                                                 \
    do {                                                                       \
        if (k + 1 >= n) {                                                      \
            errno = E2BIG;                                                     \
            return -1;                                                         \
        }                                                                      \
        s[k++] = (c);                                                          \
    } while (0)
    for (const char *f = fmt; *f; f++) {
        if (*f != '%') {
            PUT(*f);
            continue;
        }
        if (*++f == '%') {
            PUT('%');
            continue;
        }
        char fill = ' ', style = '+';
        int nosym = 0, leftj = 0;
        for (;; f++) {
            if (*f == '=' && f[1]) {
                fill = *++f;
            } else if (*f == '^') {
            } else if (*f == '+' || *f == '(') {
                style = *f;
            } else if (*f == '!') {
                nosym = 1;
            } else if (*f == '-') {
                leftj = 1;
            } else {
                break;
            }
        }
        int width = 0, left = -1, right = -1;
        while (*f >= '0' && *f <= '9') {
            width = width * 10 + (*f++ - '0');
        }
        if (*f == '#') {
            left = 0;
            for (f++; *f >= '0' && *f <= '9'; f++) {
                left = left * 10 + (*f - '0');
            }
        }
        if (*f == '.') {
            right = 0;
            for (f++; *f >= '0' && *f <= '9'; f++) {
                right = right * 10 + (*f - '0');
            }
        }
        if (*f != 'i' && *f != 'n') {
            errno = EINVAL;
            return -1;
        }

        int intl = *f == 'i';
        double v = va_arg(ap, double);
        int neg = v < 0 || (v == 0 && __builtin_signbit(v));
        char frac = intl ? lc->int_frac_digits : lc->frac_digits;
        const char *sym = nosym  ? ""
                          : intl ? lc->int_curr_symbol
                                 : lc->currency_symbol;
        const char *dp = *lc->mon_decimal_point ? lc->mon_decimal_point : ".";
        if (right < 0) {
            right = frac == CHAR_MAX ? 2 : frac;
        }

        char num[400], body[512];
        snprintf(num, sizeof num, "%.*f", right > 100 ? 100 : right,
                 neg ? -v : v);
        char *point = strchr(num, '.');
        int ilen = point ? (int)(point - num) : (int)strlen(num);
        int pad = left > ilen ? left - ilen : 0;
        if (pad + ilen + (int)strlen(dp) + right + 64 > (int)sizeof body) {
            errno = E2BIG;
            return -1;
        }
        size_t b = 0;
        if (neg) {
            body[b++] = style == '(' ? '(' : '-';
        } else if (left >= 0) {
            body[b++] = ' ';
        }
        b += (size_t)snprintf(body + b, sizeof body - b, "%s", sym);
        memset(body + b, fill, (size_t)pad);
        b += (size_t)pad;
        memcpy(body + b, num, (size_t)ilen);
        b += (size_t)ilen;
        if (right > 0) {
            b += (size_t)snprintf(body + b, sizeof body - b, "%s%s", dp,
                                  point + 1);
        }
        if (style == '(' && (neg || left >= 0)) {
            body[b++] = neg ? ')' : ' ';
        }
        int room = width > (int)b ? width - (int)b : 0;
        for (int i = 0; !leftj && i < room; i++) {
            PUT(' ');
        }
        for (size_t i = 0; i < b; i++) {
            PUT(body[i]);
        }
        for (int i = 0; leftj && i < room; i++) {
            PUT(' ');
        }
    }
    s[k] = 0;
    return (ssize_t)k;
#undef PUT
}

ssize_t strfmon(char *__restrict s, size_t n, const char *__restrict fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    ssize_t r = vstrfmon(s, n, fmt, ap);
    va_end(ap);
    return r;
}

ssize_t strfmon_l(char *__restrict s, size_t n, locale_t loc,
                  const char *__restrict fmt, ...) {
    (void)loc;
    va_list ap;
    va_start(ap, fmt);
    ssize_t r = vstrfmon(s, n, fmt, ap);
    va_end(ap);
    return r;
}
