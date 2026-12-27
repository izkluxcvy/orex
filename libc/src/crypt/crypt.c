#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char B64[] =
    "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";

struct sha512 {
    uint64_t h[8];
    uint64_t len;
    unsigned char buf[128];
};

static const uint64_t K512[80] = {
    0x428a2f98d728ae22, 0x7137449123ef65cd, 0xb5c0fbcfec4d3b2f,
    0xe9b5dba58189dbbc, 0x3956c25bf348b538, 0x59f111f1b605d019,
    0x923f82a4af194f9b, 0xab1c5ed5da6d8118, 0xd807aa98a3030242,
    0x12835b0145706fbe, 0x243185be4ee4b28c, 0x550c7dc3d5ffb4e2,
    0x72be5d74f27b896f, 0x80deb1fe3b1696b1, 0x9bdc06a725c71235,
    0xc19bf174cf692694, 0xe49b69c19ef14ad2, 0xefbe4786384f25e3,
    0x0fc19dc68b8cd5b5, 0x240ca1cc77ac9c65, 0x2de92c6f592b0275,
    0x4a7484aa6ea6e483, 0x5cb0a9dcbd41fbd4, 0x76f988da831153b5,
    0x983e5152ee66dfab, 0xa831c66d2db43210, 0xb00327c898fb213f,
    0xbf597fc7beef0ee4, 0xc6e00bf33da88fc2, 0xd5a79147930aa725,
    0x06ca6351e003826f, 0x142929670a0e6e70, 0x27b70a8546d22ffc,
    0x2e1b21385c26c926, 0x4d2c6dfc5ac42aed, 0x53380d139d95b3df,
    0x650a73548baf63de, 0x766a0abb3c77b2a8, 0x81c2c92e47edaee6,
    0x92722c851482353b, 0xa2bfe8a14cf10364, 0xa81a664bbc423001,
    0xc24b8b70d0f89791, 0xc76c51a30654be30, 0xd192e819d6ef5218,
    0xd69906245565a910, 0xf40e35855771202a, 0x106aa07032bbd1b8,
    0x19a4c116b8d2d0c8, 0x1e376c085141ab53, 0x2748774cdf8eeb99,
    0x34b0bcb5e19b48a8, 0x391c0cb3c5c95a63, 0x4ed8aa4ae3418acb,
    0x5b9cca4f7763e373, 0x682e6ff3d6b2b8a3, 0x748f82ee5defb2fc,
    0x78a5636f43172f60, 0x84c87814a1f0ab72, 0x8cc702081a6439ec,
    0x90befffa23631e28, 0xa4506cebde82bde9, 0xbef9a3f7b2c67915,
    0xc67178f2e372532b, 0xca273eceea26619c, 0xd186b8c721c0c207,
    0xeada7dd6cde0eb1e, 0xf57d4f7fee6ed178, 0x06f067aa72176fba,
    0x0a637dc5a2c898a6, 0x113f9804bef90dae, 0x1b710b35131c471b,
    0x28db77f523047d84, 0x32caab7b40c72493, 0x3c9ebe0a15c9bebc,
    0x431d67c49c100d4c, 0x4cc5d4becb3e42b6, 0x597f299cfc657e2a,
    0x5fcb6fab3ad6faec, 0x6c44198c4a475817};

static uint64_t ror(uint64_t x, int n) { return x >> n | x << (64 - n); }

static void sha512_block(struct sha512 *c, const unsigned char *p) {
    uint64_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = 0;
        for (int j = 0; j < 8; j++) {
            w[i] = w[i] << 8 | p[i * 8 + j];
        }
    }
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = ror(w[i - 15], 1) ^ ror(w[i - 15], 8) ^ w[i - 15] >> 7;
        uint64_t s1 = ror(w[i - 2], 19) ^ ror(w[i - 2], 61) ^ w[i - 2] >> 6;
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint64_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 80; i++) {
        uint64_t t1 = h + (ror(e, 14) ^ ror(e, 18) ^ ror(e, 41)) +
                      ((e & f) ^ (~e & g)) + K512[i] + w[i];
        uint64_t t2 = (ror(a, 28) ^ ror(a, 34) ^ ror(a, 39)) +
                      ((a & b) ^ (a & cc) ^ (b & cc));
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = cc;
        cc = b;
        b = a;
        a = t1 + t2;
    }
    c->h[0] += a;
    c->h[1] += b;
    c->h[2] += cc;
    c->h[3] += d;
    c->h[4] += e;
    c->h[5] += f;
    c->h[6] += g;
    c->h[7] += h;
}

static void sha512_init(struct sha512 *c) {
    static const uint64_t iv[8] = {0x6a09e667f3bcc908, 0xbb67ae8584caa73b,
                                   0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
                                   0x510e527fade682d1, 0x9b05688c2b3e6c1f,
                                   0x1f83d9abfb41bd6b, 0x5be0cd19137e2179};
    memcpy(c->h, iv, sizeof(iv));
    c->len = 0;
}

static void sha512_add(struct sha512 *c, const void *data, size_t n) {
    const unsigned char *p = data;
    while (n) {
        size_t have = c->len % 128;
        size_t take = 128 - have < n ? 128 - have : n;
        memcpy(c->buf + have, p, take);
        c->len += take;
        p += take;
        n -= take;
        if ((c->len % 128) == 0) {
            sha512_block(c, c->buf);
        }
    }
}

static void sha512_end(struct sha512 *c, unsigned char out[64]) {
    uint64_t bits = c->len * 8;
    unsigned char pad[144] = {0x80};
    size_t have = c->len % 128;
    size_t n = (have < 112 ? 112 : 240) - have;
    for (int i = 0; i < 8; i++) {
        pad[n + 8 + i] = (unsigned char)(bits >> (56 - 8 * i));
    }
    sha512_add(c, pad, n + 16);
    for (int i = 0; i < 64; i++) {
        out[i] = (unsigned char)(c->h[i / 8] >> (56 - 8 * (i % 8)));
    }
}

static void sha512_seq(unsigned char out[], const unsigned char dig[64],
                       size_t n) {
    for (size_t i = 0; i < n; i++) {
        out[i] = dig[i];
    }
}

static char *sha512_crypt(const char *key, const char *setting, char *out,
                          size_t outn) {
    const char *s = setting + 3;
    unsigned long rounds = 5000;
    int custom = 0;
    if (!strncmp(s, "rounds=", 7)) {
        char *end;
        unsigned long r = strtoul(s + 7, &end, 10);
        if (end == s + 7 || *end != '$') {
            errno = EINVAL;
            return nullptr;
        }
        rounds = r < 1000 ? 1000 : r > 999999999 ? 999999999 : r;
        custom = 1;
        s = end + 1;
    }
    size_t slen = strcspn(s, "$");
    slen = slen > 16 ? 16 : slen;
    size_t klen = strlen(key);

    struct sha512 c;
    unsigned char a[64], b[64], dp[64], ds[64];
    sha512_init(&c);
    sha512_add(&c, key, klen);
    sha512_add(&c, s, slen);
    sha512_add(&c, key, klen);
    sha512_end(&c, b);
    sha512_init(&c);
    sha512_add(&c, key, klen);
    sha512_add(&c, s, slen);
    size_t n;
    for (n = klen; n > 64; n -= 64) {
        sha512_add(&c, b, 64);
    }
    sha512_add(&c, b, n);
    for (n = klen; n; n >>= 1) {
        n & 1 ? sha512_add(&c, b, 64) : sha512_add(&c, key, klen);
    }
    sha512_end(&c, a);
    sha512_init(&c);
    for (n = 0; n < klen; n++) {
        sha512_add(&c, key, klen);
    }
    sha512_end(&c, dp);
    sha512_init(&c);
    for (n = 0; n < 16U + a[0]; n++) {
        sha512_add(&c, s, slen);
    }
    sha512_end(&c, ds);
    unsigned char *pseq = malloc(klen + 1);
    unsigned char sseq[16];
    if (!pseq) {
        return nullptr;
    }
    sha512_seq(pseq, dp, klen);
    sha512_seq(sseq, ds, slen);
    for (unsigned long r = 0; r < rounds; r++) {
        sha512_init(&c);
        r & 1 ? sha512_add(&c, pseq, klen) : sha512_add(&c, a, 64);
        if (r % 3) {
            sha512_add(&c, sseq, slen);
        }
        if (r % 7) {
            sha512_add(&c, pseq, klen);
        }
        r & 1 ? sha512_add(&c, a, 64) : sha512_add(&c, pseq, klen);
        sha512_end(&c, a);
    }
    memset_explicit(pseq, 0, klen);
    free(pseq);

    int len = custom ? snprintf(out, outn, "$6$rounds=%lu$%.*s$", rounds,
                                (int)slen, s)
                     : snprintf(out, outn, "$6$%.*s$", (int)slen, s);
    char *p = out + len;
    static const unsigned char order[21][3] = {
        {0, 21, 42},  {22, 43, 1},  {44, 2, 23},  {3, 24, 45},  {25, 46, 4},
        {47, 5, 26},  {6, 27, 48},  {28, 49, 7},  {50, 8, 29},  {9, 30, 51},
        {31, 52, 10}, {53, 11, 32}, {12, 33, 54}, {34, 55, 13}, {56, 14, 35},
        {15, 36, 57}, {37, 58, 16}, {59, 17, 38}, {18, 39, 60}, {40, 61, 19},
        {62, 20, 41}};
    for (int i = 0; i < 21; i++) {
        uint32_t w = (uint32_t)a[order[i][0]] << 16 |
                     (uint32_t)a[order[i][1]] << 8 | a[order[i][2]];
        for (int j = 0; j < 4; j++, w >>= 6) {
            *p++ = B64[w & 63];
        }
    }
    *p++ = B64[a[63] & 63];
    *p++ = B64[a[63] >> 6];
    *p = '\0';
    memset_explicit(a, 0, sizeof(a));
    memset_explicit(b, 0, sizeof(b));
    memset_explicit(&c, 0, sizeof(c));
    return out;
}

char *crypt(const char *key, const char *salt) {
    static char out[128];
    if (!strncmp(salt, "$6$", 3)) {
        return sha512_crypt(key, salt, out, sizeof(out));
    }
    errno = EINVAL;
    return nullptr;
}
