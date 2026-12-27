#include <err.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void vwarnc(int code, const char *fmt, va_list ap) {
    fprintf(stderr, "%s: ", getprogname());
    if (fmt) {
        vfprintf(stderr, fmt, ap);
        fputs(": ", stderr);
    }
    fprintf(stderr, "%s\n", strerror(code));
}

void vwarnx(const char *fmt, va_list ap) {
    fprintf(stderr, "%s: ", getprogname());
    if (fmt) {
        vfprintf(stderr, fmt, ap);
    }
    fputc('\n', stderr);
}

void vwarn(const char *fmt, va_list ap) { vwarnc(errno, fmt, ap); }

void verrc(int eval, int code, const char *fmt, va_list ap) {
    vwarnc(code, fmt, ap);
    exit(eval);
}

void verr(int eval, const char *fmt, va_list ap) {
    verrc(eval, errno, fmt, ap);
}

void verrx(int eval, const char *fmt, va_list ap) {
    vwarnx(fmt, ap);
    exit(eval);
}

#define VA(call)                                                               \
    va_list ap;                                                                \
    va_start(ap, fmt);                                                         \
    call;                                                                      \
    va_end(ap)

void warn(const char *fmt, ...) { VA(vwarn(fmt, ap)); }
void warnx(const char *fmt, ...) { VA(vwarnx(fmt, ap)); }
void warnc(int code, const char *fmt, ...) { VA(vwarnc(code, fmt, ap)); }
void err(int eval, const char *fmt, ...) { VA(verr(eval, fmt, ap)); }
void errx(int eval, const char *fmt, ...) { VA(verrx(eval, fmt, ap)); }
void errc(int eval, int code, const char *fmt, ...) {
    VA(verrc(eval, code, fmt, ap));
}
