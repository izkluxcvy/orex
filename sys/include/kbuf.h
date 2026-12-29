#pragma once

#include <stddef.h>
#include <stdint.h>

// Text made in a buffer of a fixed size, as /proc's files are. What does not
// fit is dropped.
struct kbuf {
    char *text;
    size_t size;
    size_t len;
};

static inline void kbuf_put_char(struct kbuf *buf, char c) {
    if (buf->len < buf->size) {
        buf->text[buf->len++] = c;
    }
}

// As the kernel's printf, but into the buffer.
[[gnu::format(printf, 2, 3)]] void kbuf_printf(struct kbuf *buf,
                                               const char *fmt, ...);

// Put text that a user chose. What would break the line is put as \ooo, its
// number in octal:
// \, DEL and all characters before first_plain.
static inline void kbuf_put_escaped(struct kbuf *buf, const char *text,
                                    char first_plain) {
    for (; *text; text++) {
        unsigned char c = *text;
        if (c < first_plain || c == 0x7f || c == '\\') {
            kbuf_put_char(buf, '\\');
            kbuf_put_char(buf, '0' + (c >> 6));
            kbuf_put_char(buf, '0' + ((c >> 3) & 7));
            kbuf_put_char(buf, '0' + (c & 7));
        } else {
            kbuf_put_char(buf, *text);
        }
    }
}

// The last value of a line may have spaces; a word, which others follow, may
// not.
static inline void kbuf_put_last(struct kbuf *buf, const char *text) {
    kbuf_put_escaped(buf, text, ' ');
}
static inline void kbuf_put_word(struct kbuf *buf, const char *text) {
    kbuf_put_escaped(buf, text, ' ' + 1);
}
