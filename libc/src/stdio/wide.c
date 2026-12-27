#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

#include <stdio_impl.h>

int fwide(FILE *f, int mode) {
    FLOCK(f);
    if (!f->orientation && mode) {
        f->orientation = mode > 0 ? 1 : -1;
    }
    int r = f->orientation;
    FUNLOCK(f);
    return r;
}

static wint_t getwc_unlocked(FILE *f) {
    if (!f->orientation) {
        f->orientation = 1;
    }
    mbstate_t st = {0};
    while (1) {
        int c = getc_unlocked(f);
        if (c == EOF) {
            if (!mbsinit(&st)) {
                f->flags |= F_ERR;
                errno = EILSEQ;
            }
            return WEOF;
        }
        char b = (char)c;
        wchar_t wc;
        size_t k = mbrtowc(&wc, &b, 1, &st);
        if (k == (size_t)-1) {
            f->flags |= F_ERR;
            return WEOF;
        }
        if (k != (size_t)-2) {
            return (wint_t)wc;
        }
    }
}

wint_t fgetwc(FILE *f) {
    FLOCK(f);
    wint_t c = getwc_unlocked(f);
    FUNLOCK(f);
    return c;
}

wint_t getwc(FILE *f) { return fgetwc(f); }
wint_t getwchar() { return fgetwc(stdin); }

wint_t ungetwc(wint_t c, FILE *f) {
    char b[4];
    size_t k;
    if (c == WEOF || (k = wcrtomb(b, (wchar_t)c, nullptr)) == (size_t)-1) {
        return WEOF;
    }
    FLOCK(f);
    if (!f->orientation) {
        f->orientation = 1;
    }
    wint_t r = c;
    for (size_t i = k; i-- > 0;) {
        if (ungetc(b[i], f) == EOF) {
            r = WEOF;
            break;
        }
    }
    FUNLOCK(f);
    return r;
}

static wint_t putwc_unlocked(wchar_t c, FILE *f) {
    if (!f->orientation) {
        f->orientation = 1;
    }
    char b[4];
    size_t k = wcrtomb(b, c, nullptr);
    if (k == (size_t)-1) {
        f->flags |= F_ERR;
        return WEOF;
    }
    for (size_t i = 0; i < k; i++) {
        if (putc_unlocked(b[i], f) == EOF) {
            return WEOF;
        }
    }
    return (wint_t)c;
}

wint_t fputwc(wchar_t c, FILE *f) {
    FLOCK(f);
    wint_t r = putwc_unlocked(c, f);
    FUNLOCK(f);
    return r;
}

wint_t putwc(wchar_t c, FILE *f) { return fputwc(c, f); }
wint_t putwchar(wchar_t c) { return fputwc(c, stdout); }

wchar_t *fgetws(wchar_t *__restrict s, int n, FILE *__restrict f) {
    if (n <= 0) {
        errno = EINVAL;
        return nullptr;
    }
    FLOCK(f);
    int i = 0;
    while (i < n - 1) {
        wint_t c = getwc_unlocked(f);
        if (c == WEOF) {
            if (!i || (f->flags & F_ERR)) {
                FUNLOCK(f);
                return nullptr;
            }
            break;
        }
        s[i++] = (wchar_t)c;
        if (c == '\n') {
            break;
        }
    }
    s[i] = 0;
    FUNLOCK(f);
    return s;
}

int fputws(const wchar_t *__restrict s, FILE *__restrict f) {
    FLOCK(f);
    for (; *s; s++) {
        if (putwc_unlocked(*s, f) == WEOF) {
            FUNLOCK(f);
            return -1;
        }
    }
    FUNLOCK(f);
    return 0;
}

/*
 * wprintf
 */

static int finish(int err, size_t count) {
    if (err) {
        return -1;
    }
    if (count > INT_MAX) {
        errno = EOVERFLOW;
        return -1;
    }
    return (int)count;
}

static int file_wwrite(struct sink *s, const wchar_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (putwc_unlocked(p[i], s->ctx) == WEOF) {
            return -1;
        }
    }
    return 0;
}

int vfwprintf(FILE *__restrict f, const wchar_t *__restrict fmt, va_list ap) {
    struct sink s = {.wwrite = file_wwrite, .ctx = f};
    FLOCK(f);
    int err = __vwprintf_core(&s, fmt, ap);
    FUNLOCK(f);
    return finish(err, s.count);
}

int vwprintf(const wchar_t *__restrict fmt, va_list ap) {
    return vfwprintf(stdout, fmt, ap);
}

int fwprintf(FILE *__restrict f, const wchar_t *__restrict fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfwprintf(f, fmt, ap);
    va_end(ap);
    return r;
}

int wprintf(const wchar_t *__restrict fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfwprintf(stdout, fmt, ap);
    va_end(ap);
    return r;
}

struct wstr {
    wchar_t *buf;
    size_t cap, used;
};

static int str_wwrite(struct sink *s, const wchar_t *p, size_t n) {
    struct wstr *c = s->ctx;
    size_t room = c->cap ? c->cap - 1 - c->used : 0;
    size_t k = n < room ? n : room;
    wmemcpy(c->buf + c->used, p, k);
    c->used += k;
    return 0;
}

int vswprintf(wchar_t *__restrict buf, size_t n, const wchar_t *__restrict fmt,
              va_list ap) {
    struct wstr c = {.buf = buf, .cap = n};
    struct sink s = {.wwrite = str_wwrite, .ctx = &c};
    int err = __vwprintf_core(&s, fmt, ap);
    if (n) {
        buf[c.used] = 0;
    }
    if (!err && s.count >= n) {
        errno = EOVERFLOW;
        return -1;
    }
    return finish(err, s.count);
}

int swprintf(wchar_t *__restrict buf, size_t n, const wchar_t *__restrict fmt,
             ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vswprintf(buf, n, fmt, ap);
    va_end(ap);
    return r;
}

/*
 * wscanf
 */

static int file_get(struct source *s) {
    wint_t c = getwc_unlocked(s->ctx);
    return c == WEOF ? EOF : (int)c;
}

static void file_unget(struct source *s, int c) { ungetwc((wint_t)c, s->ctx); }

int vfwscanf(FILE *__restrict f, const wchar_t *__restrict fmt, va_list ap) {
    struct source s = {.get = file_get, .unget = file_unget, .ctx = f};
    FLOCK(f);
    int r = __vwscanf_core(&s, fmt, ap);
    FUNLOCK(f);
    return r;
}

int vwscanf(const wchar_t *__restrict fmt, va_list ap) {
    return vfwscanf(stdin, fmt, ap);
}

static int str_get(struct source *s) {
    const wchar_t **p = s->ctx;
    return **p ? (int)*(*p)++ : EOF;
}

static void str_unget(struct source *s, int c) {
    (void)c;
    const wchar_t **p = s->ctx;
    (*p)--;
}

int vswscanf(const wchar_t *__restrict str, const wchar_t *__restrict fmt,
             va_list ap) {
    const wchar_t *p = str;
    struct source s = {.get = str_get, .unget = str_unget, .ctx = &p};
    return __vwscanf_core(&s, fmt, ap);
}

int fwscanf(FILE *__restrict f, const wchar_t *__restrict fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfwscanf(f, fmt, ap);
    va_end(ap);
    return r;
}

int wscanf(const wchar_t *__restrict fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vfwscanf(stdin, fmt, ap);
    va_end(ap);
    return r;
}

int swscanf(const wchar_t *__restrict str, const wchar_t *__restrict fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vswscanf(str, fmt, ap);
    va_end(ap);
    return r;
}

/*
 * open_wmemstream
 */

struct wmem {
    wchar_t *buf;
    size_t cap, len, pos;
    mbstate_t st;
    wchar_t **user_buf;
    size_t *user_size;
};

static void wpublish(struct wmem *m) {
    *m->user_buf = m->buf;
    *m->user_size = m->pos < m->len ? m->pos : m->len;
}

static ssize_t wmem_write(FILE *f, const unsigned char *buf, size_t n) {
    struct wmem *m = f->cookie;
    for (size_t i = 0; i < n; i++) {
        wchar_t wc;
        size_t k = mbrtowc(&wc, (const char *)buf + i, 1, &m->st);
        if (k == (size_t)-1) {
            return -1;
        }
        if (k == (size_t)-2) {
            continue;
        }
        if (m->pos + 2 > m->cap) {
            size_t cap = m->cap * 2 > m->pos + 2 ? m->cap * 2 : m->pos + 2;
            wchar_t *grow = realloc(m->buf, cap * sizeof(*grow));
            if (!grow) {
                return -1;
            }
            wmemset(grow + m->cap, 0, cap - m->cap);
            m->buf = grow;
            m->cap = cap;
        }
        m->buf[m->pos++] = wc;
        if (m->pos > m->len) {
            m->len = m->pos;
        }
        m->buf[m->len] = 0;
    }
    wpublish(m);
    return 0;
}

static off_t wmem_seek(FILE *f, off_t off, int whence) {
    struct wmem *m = f->cookie;
    off_t base = whence == SEEK_SET   ? 0
                 : whence == SEEK_CUR ? (off_t)m->pos
                                      : (off_t)m->len;
    if (off < -base) {
        errno = EINVAL;
        return -1;
    }
    size_t to = (size_t)(base + off);
    if (to + 1 > m->cap) {
        wchar_t *grow = realloc(m->buf, (to + 1) * sizeof *grow);
        if (!grow) {
            return -1;
        }
        wmemset(grow + m->cap, 0, to + 1 - m->cap);
        m->buf = grow, m->cap = to + 1;
    }
    m->pos = to;
    wpublish(m);
    return (off_t)to;
}

static int wmem_close(FILE *f) {
    struct wmem *m = f->cookie;
    wpublish(m);
    free(m);
    return 0;
}

FILE *open_wmemstream(wchar_t **buf, size_t *size) {
    struct wmem *m = calloc(1, sizeof *m);
    if (!m || !(m->buf = calloc(1, sizeof(wchar_t)))) {
        free(m);
        return NULL;
    }
    m->cap = 1;
    m->user_buf = buf;
    m->user_size = size;
    wpublish(m);
    FILE *f = __file_new(-1, F_NORD | F_NOBUF | F_BUFSET);
    if (!f) {
        free(m->buf);
        free(m);
        return NULL;
    }
    f->cookie = m;
    f->write = wmem_write;
    f->seek = wmem_seek;
    f->close = wmem_close;
    f->orientation = 1;
    return f;
}

/*
 * wcsftime
 */

size_t wcsftime(wchar_t *__restrict s, size_t n, const wchar_t *__restrict fmt,
                const struct tm *__restrict tm) {
    const wchar_t *f = fmt;
    size_t len = wcsrtombs(NULL, &f, 0, NULL);
    if (len == (size_t)-1) {
        return 0;
    }
    char *mfmt = malloc(len + 1), *out = NULL;
    size_t r = 0, cap = 4 * n + 64;
    if (mfmt && (out = malloc(cap))) {
        f = fmt;
        wcsrtombs(mfmt, &f, len + 1, NULL);
        size_t k = strftime(out, cap, mfmt, tm);
        if (k || !*mfmt) {
            const char *p = out;
            r = mbsrtowcs(s, &p, n, NULL);
            if (r == (size_t)-1 || p) {
                r = 0;
            }
        }
    }
    free(mfmt);
    free(out);
    return r;
}
