#pragma once

#include <regex.h>
#include <stddef.h>
#include <stdint.h>
#include <wctype.h>

enum {
    O_CHAR,
    O_ANY,
    O_ANYNL,
    O_SET,
    O_SPLIT,
    O_LOOP,
    O_LOOPMIN,
    O_JMP,
    O_SAVE,
    O_BOL,
    O_EOL,
    O_WORD,
    O_BREF,
    O_MARK,
    O_NONEMPTY,
    O_MATCH,
};

struct inst {
    int op, x, y;
};

struct range {
    uint32_t lo, hi;
};

struct set {
    int neg, nranges, ncls, ready;
    struct range *ranges;
    wctype_t cls[12];
    uint64_t ascii[2];
};

struct re {
    struct inst *prog;
    int n;
    struct set *sets;
    int nsets;
    int nsub, flags, has_bref;
    int nmarks;
    int has_min;
};

static inline size_t __re_char(const char *s, size_t i, size_t n, uint32_t *c) {
    unsigned char b = (unsigned char)s[i];
    if (b < 0x80) {
        *c = b;
        return 1;
    }
    extern size_t __re_mbchar(const char *s, size_t n, uint32_t *c);
    return __re_mbchar(s + i, n - i, c);
}

int __re_set_match(const struct set *st, uint32_t c, int icase);
