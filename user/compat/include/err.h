#pragma once

#include <stdarg.h>

[[noreturn]] void err(int eval, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
[[noreturn]] void errx(int eval, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
[[noreturn]] void errc(int eval, int code, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
[[noreturn]] void verr(int eval, const char *fmt, va_list ap);
[[noreturn]] void verrx(int eval, const char *fmt, va_list ap);
[[noreturn]] void verrc(int eval, int code, const char *fmt, va_list ap);
void warn(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void warnx(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void warnc(int code, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
void vwarn(const char *fmt, va_list ap);
void vwarnx(const char *fmt, va_list ap);
void vwarnc(int code, const char *fmt, va_list ap);
