#include <errno.h>
#include <iconv.h>
#include <langinfo.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern const uint16_t __jis0208[94 * 94];
extern const uint16_t __jis0208_rev[][2];
extern const unsigned __jis0208_rev_n;

enum {
    C_UTF8,
    C_UTF16,
    C_UTF16LE,
    C_UTF16BE,
    C_UTF32,
    C_UTF32LE,
    C_UTF32BE,
    C_UCS2,
    C_UCS2LE,
    C_UCS4,
    C_UCS4LE,
    C_WCHAR,
    C_ASCII,
    C_LATIN1,
    C_LATIN9,
    C_CP1252,
    C_EUCJP,
    C_SJIS,
    C_ISO2022JP,
};

static const struct {
    const char *name;
    int code;
} names[] = {
    {"utf8", C_UTF8},           {"utf16", C_UTF16},
    {"utf16le", C_UTF16LE},     {"utf16be", C_UTF16BE},
    {"utf32", C_UTF32},         {"utf32le", C_UTF32LE},
    {"utf32be", C_UTF32BE},     {"ucs2", C_UCS2},
    {"ucs2le", C_UCS2LE},       {"ucs2be", C_UCS2},
    {"ucs4", C_UCS4},           {"ucs4le", C_UCS4LE},
    {"ucs4be", C_UCS4},         {"wchart", C_WCHAR},
    {"ascii", C_ASCII},         {"usascii", C_ASCII},
    {"ansix3.41968", C_ASCII},  {"iso88591", C_LATIN1},
    {"latin1", C_LATIN1},       {"iso885915", C_LATIN9},
    {"latin9", C_LATIN9},       {"cp1252", C_CP1252},
    {"windows1252", C_CP1252},  {"eucjp", C_EUCJP},
    {"shiftjis", C_SJIS},       {"sjis", C_SJIS},
    {"iso2022jp", C_ISO2022JP},
};

#define F_TRANSLIT 1
#define F_IGNORE   2

struct cd {
    int from, to, flags;
    unsigned in_state;
    unsigned out_state;
};

static int lookup(const char *s, size_t n) {
    char b[24];
    if (!n || (n == 4 && !strncmp(s, "char", 4))) {
        s = nl_langinfo(CODESET);
        n = strlen(s);
    }
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] != '-' && s[i] != '_') {
            if (k == sizeof(b) - 1) {
                return -1;
            }
            char c = s[i];
            b[k++] = c >= 'A' && c <= 'Z' ? (char)(c | 0x20) : c;
        }
    }
    b[k] = 0;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!strcmp(b, names[i].name)) {
            return names[i].code;
        }
    }
    return -1;
}

iconv_t iconv_open(const char *to, const char *from) {
    const char *slash = strstr(to, "//");
    int flags = 0;
    if (slash) {
        for (const char *p = slash; *p;) {
            if (!strncmp(p, "//TRANSLIT", 10)) {
                flags |= F_TRANSLIT;
                p += 10;
            } else if (!strncmp(p, "//IGNORE", 8)) {
                flags |= F_IGNORE;
                p += 8;
            } else if (!strcmp(p, "//")) {
                break;
            } else {
                errno = EINVAL;
                return (iconv_t)-1;
            }
        }
    }
    const char *fslash = strstr(from, "//");
    int t = lookup(to, slash ? (size_t)(slash - to) : strlen(to));
    int f = lookup(from, fslash ? (size_t)(fslash - from) : strlen(from));
    if (t < 0 || f < 0) {
        errno = EINVAL;
        return (iconv_t)-1;
    }
    struct cd *cd = calloc(1, sizeof(*cd));
    if (!cd) {
        return (iconv_t)-1;
    }
    cd->from = f;
    cd->to = t;
    cd->flags = flags;
    return cd;
}

int iconv_close(iconv_t cd) {
    free(cd);
    return 0;
}

/*
 * decode
 */

#define NONE 0xffff'ffffU

static const uint16_t cp1252_hi[32] = {
    0x20ac, 0,      0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
    0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0,      0x017d, 0,
    0,      0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
    0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0,      0x017e, 0x0178,
};

static const uint16_t latin9_diff[8][2] = {
    {0xa4, 0x20ac}, {0xa6, 0x0160}, {0xa8, 0x0161}, {0xb4, 0x017d},
    {0xb8, 0x017e}, {0xbc, 0x0152}, {0xbd, 0x0153}, {0xbe, 0x0178},
};

static unsigned get16(const unsigned char *p, int le) {
    if (le) {
        return (unsigned)p[0] | (unsigned)p[1] << 8;
    } else {
        return (unsigned)p[0] << 8 | (unsigned)p[1];
    }
}

static unsigned get32(const unsigned char *p, int le) {
    if (le) {
        return (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 |
               (unsigned)p[3] << 24;
    } else {
        return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 |
               (unsigned)p[2] << 8 | (unsigned)p[3];
    }
}

static unsigned jis(unsigned hi, unsigned lo) {
    return __jis0208[(hi - 0x21) * 94 + (lo - 0x21)];
}

static int valid(unsigned c) {
    return c < 0x110000 && (c < 0xd800 || c >= 0xe000);
}

static long decode(struct cd *cd, const unsigned char *p, size_t n,
                   unsigned *c) {
    int le;
    switch (cd->from) {
    case C_UTF8: {
        if (p[0] < 0x80) {
            *c = p[0];
            return 1;
        }
        size_t len = p[0] >= 0xc2 && p[0] < 0xe0   ? 2
                     : p[0] >= 0xe0 && p[0] < 0xf0 ? 3
                     : p[0] >= 0xf0 && p[0] < 0xf5 ? 4
                                                   : 0;
        if (!len) {
            return -1;
        }
        unsigned v = p[0] & (0x7f >> len);
        for (size_t i = 1; i < len; i++) {
            if (i >= n) {
                return -2;
            }
            if ((p[i] & 0xc0) != 0x80) {
                return -1;
            }
            v = v << 6 | (p[i] & 0x3f);
        }
        static const unsigned min[5] = {0, 0, 0x80, 0x800, 0x10000};
        if (v < min[len] || !valid(v)) {
            return -1;
        }
        *c = v;
        return (long)len;
    }
    case C_UTF16:
    case C_UCS2:
    case C_UCS2LE:
    case C_UTF16LE:
    case C_UTF16BE: {
        if (n < 2) {
            return -2;
        }
        if (cd->from == C_UTF16 && !cd->in_state) {
            unsigned b = get16(p, 0);
            cd->in_state = b == 0xfffe ? 1 : 2;
            if (b == 0xfffe || b == 0xfeff) {
                *c = NONE;
                return 2;
            }
        }
        le = cd->from == C_UTF16LE || cd->from == C_UCS2LE ||
             (cd->from == C_UTF16 && cd->in_state == 1);
        unsigned v = get16(p, le);
        if (v >= 0xd800 && v < 0xdc00 && cd->from != C_UCS2 &&
            cd->from != C_UCS2LE) {
            if (n < 4) {
                return -2;
            }
            unsigned lo = get16(p + 2, le);
            if (lo < 0xdc00 || lo >= 0xe000) {
                return -1;
            }
            *c = 0x10000 + ((v - 0xd800) << 10) + (lo - 0xdc00);
            return 4;
        }
        if (v >= 0xd800 && v < 0xe000) {
            return -1;
        }
        *c = v;
        return 2;
    }
    case C_UTF32:
    case C_UTF32LE:
    case C_UTF32BE:
    case C_UCS4:
    case C_UCS4LE:
    case C_WCHAR: {
        if (n < 4) {
            return -2;
        }
        if (cd->from == C_UTF32 && !cd->in_state) {
            unsigned b = get32(p, 0);
            cd->in_state = b == 0xfffe'0000 ? 1 : 2;
            if (b == 0xfffe'0000 || b == 0xfeff) {
                *c = NONE;
                return 4;
            }
        }
        le = cd->from == C_UTF32LE || cd->from == C_UCS4LE ||
             cd->from == C_WCHAR || (cd->from == C_UTF32 && cd->in_state == 1);
        unsigned v = get32(p, le);
        if (!valid(v)) {
            return -1;
        }
        *c = v;
        return 4;
    }
    case C_ASCII:
        if (p[0] >= 0x80) {
            return -1;
        }
        *c = p[0];
        return 1;
    case C_LATIN1:
        *c = p[0];
        return 1;
    case C_LATIN9:
        *c = p[0];
        for (int i = 0; i < 8; i++) {
            if (latin9_diff[i][0] == p[0]) {
                *c = latin9_diff[i][1];
            }
        }
        return 1;
    case C_CP1252:
        *c = p[0] >= 0x80 && p[0] < 0xa0 ? cp1252_hi[p[0] - 0x80] : p[0];
        return *c || !p[0] ? 1 : -1;
    case C_EUCJP:
        if (p[0] < 0x80) {
            *c = p[0];
            return 1;
        }
        if (n < 2) {
            return -2;
        }
        if (p[0] == 0x8e && p[1] >= 0xa1 && p[1] <= 0xdf) {
            *c = 0xff61 + (p[1] - 0xa1);
            return 2;
        }
        if (p[0] < 0xa1 || p[0] > 0xfe || p[1] < 0xa1 || p[1] > 0xfe ||
            !(*c = jis(p[0] - 0x80, p[1] - 0x80))) {
            return -1;
        }
        return 2;
    case C_SJIS: {
        unsigned a = p[0];
        if (a < 0x80) {
            *c = a;
            return 1;
        }
        if (a >= 0xa1 && a <= 0xdf) {
            *c = 0xff61 + (a - 0xa1);
            return 1;
        }
        if (!((a >= 0x81 && a <= 0x9f) || (a >= 0xe0 && a <= 0xef))) {
            return -1;
        }
        if (n < 2) {
            return -2;
        }
        unsigned b = p[1];
        if (b < 0x40 || b > 0xfc || b == 0x7f) {
            return -1;
        }
        unsigned row = (a < 0xa0 ? a - 0x81 : a - 0xc1) * 2;
        unsigned cell;
        if (b >= 0x9f) {
            row++;
            cell = b - 0x9f;
        } else {
            cell = b - (b < 0x80 ? 0x40 : 0x41);
        }
        if (!(*c = __jis0208[row * 94 + cell])) {
            return -1;
        }
        return 2;
    }
    case C_ISO2022JP:
        if (p[0] == 0x1b) { // ESC
            if (n < 3) {
                return -2;
            }
            if (p[1] == '(' && (p[2] == 'B' || p[2] == 'J')) {
                cd->in_state = 0;
            } else if (p[1] == '$' && (p[2] == '@' || p[2] == 'B')) {
                cd->in_state = 1;
            } else {
                return -1;
            }
            *c = NONE;
            return 3;
        }
        if (p[0] >= 0x80) {
            return -1;
        }
        if (!cd->in_state || p[0] < 0x21) {
            *c = p[0];
            return 1;
        }
        if (n < 2) {
            return -2;
        }
        if (p[1] < 0x21 || p[1] > 0x7e || p[0] > 0x7e ||
            !(*c = jis(p[0], p[1]))) {
            return -1;
        }
        return 2;
    }
    return -1;
}

/*
 * encode
 */

static long room(size_t n, size_t need) { return n < need ? -2 : (long)need; }

static void put16(unsigned char *o, unsigned v, int le) {
    o[le] = (unsigned char)(v >> 8);
    o[!le] = (unsigned char)v;
}

static void put32(unsigned char *o, unsigned v, int le) {
    for (int i = 0; i < 4; i++) {
        o[le ? i : 3 - i] = (unsigned char)(v >> (8 * i));
    }
}

static int jis_of(unsigned c) {
    unsigned lo = 0, hi = __jis0208_rev_n;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (__jis0208_rev[mid][0] < c) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < __jis0208_rev_n && __jis0208_rev[lo][0] == c
               ? __jis0208_rev[lo][1]
               : -1;
}

static long encode(struct cd *cd, unsigned c, unsigned char *o, size_t n) {
    long k;
    int le;
    switch (cd->to) {
    case C_UTF8:
        k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (room(n, (size_t)k) < 0) {
            return -2;
        }
        if (k == 1) {
            o[0] = (unsigned char)c;
        } else {
            for (long i = k - 1; i > 0; i--, c >>= 6) {
                o[i] = (unsigned char)(0x80 | (c & 0x3f));
            }
            o[0] = (unsigned char)((0xf00 >> k) | c);
        }
        return k;
    case C_UTF16:
    case C_UTF16LE:
    case C_UTF16BE:
    case C_UCS2:
    case C_UCS2LE: {
        int bom = cd->to == C_UTF16 && !cd->out_state;
        le = cd->to == C_UTF16LE || cd->to == C_UCS2LE;
        if (c >= 0x10000 && (cd->to == C_UCS2 || cd->to == C_UCS2LE)) {
            return -1;
        }
        k = (c >= 0x10000 ? 4 : 2) + bom * 2;
        if (room(n, (size_t)k) < 0) {
            return -2;
        }
        if (bom) {
            put16(o, 0xfeff, 0);
            o += 2;
            cd->out_state = 1;
        }
        if (c >= 0x10000) {
            put16(o, 0xd800 + ((c - 0x10000) >> 10), le);
            put16(o + 2, 0xdc00 + ((c - 0x10000) & 0x3ff), le);
        } else {
            put16(o, c, le);
        }
        return k;
    }
    case C_UTF32:
    case C_UTF32LE:
    case C_UTF32BE:
    case C_UCS4:
    case C_UCS4LE:
    case C_WCHAR: {
        int bom = cd->to == C_UTF32 && !cd->out_state;
        le = cd->to == C_UTF32LE || cd->to == C_UCS4LE || cd->to == C_WCHAR;
        k = 4 + bom * 4;
        if (room(n, (size_t)k) < 0) {
            return -2;
        }
        if (bom) {
            put32(o, 0xfeff, 0);
            o += 4;
            cd->out_state = 1;
        }
        put32(o, c, le);
        return k;
    }
    case C_ASCII:
    case C_LATIN1:
    case C_LATIN9:
    case C_CP1252: {
        int b = -1;
        if (c < 0x80 || (cd->to == C_LATIN1 && c < 0x100)) {
            b = (int)c;
        } else if (cd->to == C_LATIN9) {
            b = c < 0x100 ? (int)c : -1;
            for (int i = 0; i < 8; i++) {
                if (latin9_diff[i][0] == c) {
                    b = -1;
                }
                if (latin9_diff[i][1] == c) {
                    b = latin9_diff[i][0];
                }
            }
        } else if (cd->to == C_CP1252) {
            b = c >= 0xa0 && c < 0x100 ? (int)c : -1;
            for (int i = 0; i < 32; i++) {
                if (cp1252_hi[i] && cp1252_hi[i] == c) {
                    b = 0x80 + i;
                }
            }
        }
        if (b < 0) {
            return -1;
        }
        if (!n) {
            return -2;
        }
        o[0] = (unsigned char)b;
        return 1;
    }
    case C_EUCJP:
    case C_SJIS: {
        if (c < 0x80) {
            if (!n) {
                return -2;
            }
            o[0] = (unsigned char)c;
            return 1;
        }
        if (c >= 0xff61 && c <= 0xff9f) { // half-width kana
            k = cd->to == C_EUCJP ? 2 : 1;
            if (room(n, (size_t)k) < 0) {
                return -2;
            }
            if (k == 2) {
                o[0] = 0x8e, o[1] = (unsigned char)(0xa1 + c - 0xff61);
            } else {
                o[0] = (unsigned char)(0xa1 + c - 0xff61);
            }
            return k;
        }
        int j = jis_of(c);
        if (j < 0) {
            return -1;
        }
        if (n < 2) {
            return -2;
        }
        unsigned row = (unsigned)j / 94, cell = (unsigned)j % 94;
        if (cd->to == C_EUCJP) {
            o[0] = (unsigned char)(0xa1 + row),
            o[1] = (unsigned char)(0xa1 + cell);
        } else {
            o[0] = (unsigned char)(row / 2 + (row < 62 ? 0x81 : 0xc1));
            o[1] = (unsigned char)(row & 1 ? 0x9f + cell
                                           : cell + (cell < 63 ? 0x40 : 0x41));
        }
        return 2;
    }
    case C_ISO2022JP: {
        int j = c < 0x80 ? -2 : jis_of(c);
        if (j == -1) {
            return -1;
        }
        unsigned want = j >= 0;
        k = (want != cd->out_state ? 3 : 0) + (want ? 2 : 1);
        if (room(n, (size_t)k) < 0) {
            return -2;
        }
        if (want != cd->out_state) {
            memcpy(o, want ? "\x1b$B" : "\x1b(B", 3);
            o += 3;
            cd->out_state = want;
        }
        if (want) {
            o[0] = (unsigned char)(0x21 + j / 94),
            o[1] = (unsigned char)(0x21 + j % 94);
        } else {
            o[0] = (unsigned char)c;
        }
        return k;
    }
    }
    return -1;
}

size_t iconv(iconv_t h, char **__restrict in, size_t *__restrict inleft,
             char **__restrict out, size_t *__restrict outleft) {
    struct cd *cd = h;
    if (!in || !*in) {
        if (cd->to == C_ISO2022JP && cd->out_state && out && *out) {
            if (*outleft < 3) {
                errno = E2BIG;
                return (size_t)-1;
            }
            memcpy(*out, "\x1b(B", 3);
            *out += 3, *outleft -= 3;
        }
        cd->in_state = 0;
        if (cd->to != C_UTF16 && cd->to != C_UTF32) {
            cd->out_state = 0;
        }
        if (cd->to == C_ISO2022JP) {
            cd->out_state = 0;
        }
        return 0;
    }
    size_t irreversible = 0;
    while (*inleft) {
        unsigned c;
        struct cd save = *cd;
        long used = decode(cd, (const unsigned char *)*in, *inleft, &c);
        if (used < 0) {
            *cd = save;
            errno = used == -1 ? EILSEQ : EINVAL;
            return (size_t)-1;
        }
        if (c != NONE) {
            long w = encode(cd, c, (unsigned char *)*out, *outleft);
            if (w == -1) {
                if (cd->flags & F_IGNORE) {
                    w = 0;
                } else if (cd->flags & F_TRANSLIT) {
                    w = encode(cd, '?', (unsigned char *)*out, *outleft);
                }
                if (w >= 0) {
                    irreversible++;
                }
            }
            if (w < 0) {
                *cd = save;
                errno = w == -1 ? EILSEQ : E2BIG;
                return (size_t)-1;
            }
            *out += w, *outleft -= (size_t)w;
        }
        *in += used, *inleft -= (size_t)used;
    }
    return irreversible;
}
