#pragma once

#include <stddef.h>
#include <stdint.h>

struct kbuf {
    char *p;
    size_t n, cap;
};

static inline void kb_putc(struct kbuf *b, char c) {
    if (b->n < b->cap) {
        b->p[b->n] = c;
    }
    b->n++;
}

static inline void kb_puts(struct kbuf *b, const char *s) {
    while (*s) {
        kb_putc(b, *s++);
    }
}

static inline void kb_text(struct kbuf *b, const char *s, unsigned char min) {
    for (; *s; s++) {
        unsigned char c = *s;
        if (c < min || c == 0x7f || c == '\\') {
            kb_putc(b, '\\');
            kb_putc(b, '0' + (c >> 6));
            kb_putc(b, '0' + ((c >> 3) & 7));
            kb_putc(b, '0' + (c & 7));
        } else {
            kb_putc(b, *s);
        }
    }
}

static inline void kb_unum(struct kbuf *b, uint64_t v) {
    char d[24];
    int n = 0;
    do {
        d[n++] = '0' + v % 10;
        v /= 10;
    } while (v);
    while (n) {
        kb_putc(b, d[--n]);
    }
}

static inline void kb_hex(struct kbuf *b, uint64_t v) {
    for (int sh = 60; sh >= 0; sh -= 4) {
        kb_putc(b, "0123456789abcdef"[(v >> sh) & 15]);
    }
}

static inline void kb_num(struct kbuf *b, int64_t v) {
    if (v < 0) {
        kb_putc(b, '-');
        kb_unum(b, (uint64_t)0 - (uint64_t)v);
        return;
    }
    kb_unum(b, v);
}

static inline void kb_field(struct kbuf *b, const char *name, int64_t v) {
    kb_puts(b, name);
    kb_putc(b, ' ');
    kb_num(b, v);
    kb_putc(b, '\n');
}
