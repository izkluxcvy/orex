#include <limits.h>
#include <openssl/bn.h>
#include <openssl/err.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct bignum {
    int neg, top, cap;
    uint32_t *d;
};

struct bn_ctx {
    int unused;
};

static int grow(BIGNUM *a, int n) {
    if (n <= a->cap) {
        return 1;
    }
    int cap = n > 2 * a->cap ? n : 2 * a->cap;
    uint32_t *d = realloc(a->d, (size_t)cap * sizeof *d);
    if (!d) {
        return 0;
    }
    memset(d + a->cap, 0, (size_t)(cap - a->cap) * sizeof *d);
    a->d = d, a->cap = cap;
    return 1;
}

static void norm(BIGNUM *a) {
    while (a->top > 0 && !a->d[a->top - 1]) {
        a->top--;
    }
    if (!a->top) {
        a->neg = 0;
    }
}

BIGNUM *BN_new(void) { return calloc(1, sizeof(BIGNUM)); }

void BN_free(BIGNUM *a) {
    if (a) {
        free(a->d), free(a);
    }
}

void BN_clear_free(BIGNUM *a) {
    if (a && a->d) {
        memset(a->d, 0, (size_t)a->cap * sizeof *a->d);
    }
    BN_free(a);
}

BN_CTX *BN_CTX_new(void) { return calloc(1, sizeof(BN_CTX)); }
void BN_CTX_free(BN_CTX *c) { free(c); }

BIGNUM *BN_copy(BIGNUM *to, const BIGNUM *from) {
    if (to == from) {
        return to;
    }
    if (!grow(to, from->top)) {
        return NULL;
    }
    if (from->top) {
        memcpy(to->d, from->d, (size_t)from->top * sizeof *to->d);
    }
    to->top = from->top, to->neg = from->neg;
    return to;
}

BIGNUM *BN_dup(const BIGNUM *a) {
    BIGNUM *r = BN_new();
    if (r && !BN_copy(r, a)) {
        BN_free(r);
        return NULL;
    }
    return r;
}

int BN_set_word(BIGNUM *a, BN_ULONG w) {
    if (!grow(a, 2)) {
        return 0;
    }
    a->d[0] = (uint32_t)w, a->d[1] = (uint32_t)(w >> 32), a->top = 2,
    a->neg = 0;
    norm(a);
    return 1;
}

BN_ULONG BN_get_word(const BIGNUM *a) {
    if (a->top > 2) {
        return ULONG_MAX; // as OpenSSL: too big to say
    }
    return (a->top > 0 ? a->d[0] : 0) |
           (a->top > 1 ? (BN_ULONG)a->d[1] << 32 : 0);
}

int BN_one(BIGNUM *a) { return BN_set_word(a, 1); }
int BN_zero_ex(BIGNUM *a) { return BN_set_word(a, 0); }
int BN_is_zero(const BIGNUM *a) { return a->top == 0; }
int BN_is_one(const BIGNUM *a) {
    return a->top == 1 && a->d[0] == 1 && !a->neg;
}
int BN_is_negative(const BIGNUM *a) { return a->neg; }
void BN_set_negative(BIGNUM *a, int neg) { a->neg = a->top && neg; }

int BN_num_bits(const BIGNUM *a) {
    if (!a->top) {
        return 0;
    }
    return (a->top - 1) * 32 + (32 - __builtin_clz(a->d[a->top - 1]));
}

int BN_is_bit_set(const BIGNUM *a, int n) {
    return n >= 0 && n / 32 < a->top && (a->d[n / 32] >> (n % 32) & 1);
}

int BN_mask_bits(BIGNUM *a, int n) {
    if (n < 0 || n / 32 >= a->top) {
        return 0;
    }
    a->top = n / 32 + (n % 32 != 0);
    if (n % 32) {
        a->d[a->top - 1] &= (1u << (n % 32)) - 1;
    }
    norm(a);
    return 1;
}

static int ucmp(const uint32_t *a, int na, const uint32_t *b, int nb) {
    if (na != nb) {
        return na < nb ? -1 : 1;
    }
    for (int i = na - 1; i >= 0; i--) {
        if (a[i] != b[i]) {
            return a[i] < b[i] ? -1 : 1;
        }
    }
    return 0;
}

int BN_ucmp(const BIGNUM *a, const BIGNUM *b) {
    return ucmp(a->d, a->top, b->d, b->top);
}

int BN_cmp(const BIGNUM *a, const BIGNUM *b) {
    if (a->neg != b->neg) {
        return a->neg ? -1 : 1;
    }
    int c = BN_ucmp(a, b);
    return a->neg ? -c : c;
}

// |a| + |b| into r, and |a| - |b| where |a| >= |b|; r may be a or b.
static int uadd(BIGNUM *r, const BIGNUM *a, const BIGNUM *b) {
    int n = (a->top > b->top ? a->top : b->top) + 1;
    if (!grow(r, n)) {
        return 0;
    }
    uint64_t carry = 0;
    for (int i = 0; i < n; i++) {
        uint64_t s =
            carry + (i < a->top ? a->d[i] : 0) + (i < b->top ? b->d[i] : 0);
        r->d[i] = (uint32_t)s, carry = s >> 32;
    }
    r->top = n;
    return 1;
}

static int usub(BIGNUM *r, const BIGNUM *a, const BIGNUM *b) {
    int n = a->top;
    if (!grow(r, n)) {
        return 0;
    }
    int64_t borrow = 0;
    for (int i = 0; i < n; i++) {
        int64_t s = (int64_t)a->d[i] - (i < b->top ? b->d[i] : 0) - borrow;
        borrow = s < 0;
        r->d[i] = (uint32_t)(s + (borrow ? (int64_t)1 << 32 : 0));
    }
    r->top = n;
    return 1;
}

// a + (b with its sign flipped if negate).
static int signed_add(BIGNUM *r, const BIGNUM *a, const BIGNUM *b, int negate) {
    int bneg = b->neg ^ negate, ok;
    if (a->neg == bneg) {
        int neg = a->neg;
        ok = uadd(r, a, b);
        r->neg = neg;
    } else if (BN_ucmp(a, b) >= 0) {
        int neg = a->neg;
        ok = usub(r, a, b);
        r->neg = neg;
    } else {
        ok = usub(r, b, a);
        r->neg = bneg;
    }
    norm(r);
    return ok;
}

int BN_add(BIGNUM *r, const BIGNUM *a, const BIGNUM *b) {
    return signed_add(r, a, b, 0);
}
int BN_sub(BIGNUM *r, const BIGNUM *a, const BIGNUM *b) {
    return signed_add(r, a, b, 1);
}

int BN_mul(BIGNUM *r, const BIGNUM *a, const BIGNUM *b, BN_CTX *ctx) {
    (void)ctx;

    // Multiply each limb of a by each of b
    int n = a->top + b->top;
    uint32_t *t = calloc((size_t)(n ? n : 1), sizeof *t);
    if (!t) {
        return 0;
    }
    for (int i = 0; i < a->top; i++) {
        uint64_t carry = 0;
        for (int j = 0; j < b->top; j++) {
            uint64_t s = (uint64_t)a->d[i] * b->d[j] + t[i + j] + carry;
            t[i + j] = (uint32_t)s, carry = s >> 32;
        }
        t[i + b->top] = (uint32_t)carry;
    }

    // Put it in r
    int neg = a->neg ^ b->neg;
    free(r->d);
    r->d = t, r->cap = n ? n : 1, r->top = n, r->neg = neg;
    norm(r);
    return 1;
}

int BN_mul_word(BIGNUM *a, BN_ULONG w) {
    BIGNUM b = {0};
    if (!BN_set_word(&b, w)) {
        return 0;
    }
    int ok = BN_mul(a, a, &b, NULL);
    free(b.d);
    return ok;
}

int BN_add_word(BIGNUM *a, BN_ULONG w) {
    BIGNUM b = {0};
    int ok = BN_set_word(&b, w) && BN_add(a, a, &b);
    free(b.d);
    return ok;
}

int BN_sub_word(BIGNUM *a, BN_ULONG w) {
    BIGNUM b = {0};
    int ok = BN_set_word(&b, w) && BN_sub(a, a, &b);
    free(b.d);
    return ok;
}

// Knuth's algorithm D: q and r of the magnitudes, the divisor not zero.
static int udivmod(const BIGNUM *u, const BIGNUM *v, uint32_t **qout, int *qn,
                   uint32_t **rout, int *rn) {
    int m = u->top, n = v->top;

    // Less than the divisor: the quotient is 0
    if (ucmp(u->d, m, v->d, n) < 0) {
        *qout = calloc(1, sizeof(uint32_t)), *qn = 0;
        *rout = malloc((size_t)(m ? m : 1) * sizeof(uint32_t)), *rn = m;
        if (!*qout || !*rout) {
            free(*qout), free(*rout);
            return 0;
        }
        if (m) {
            memcpy(*rout, u->d, (size_t)m * sizeof(uint32_t));
        }
        return 1;
    }

    // Make room for the quotient and remainder
    uint32_t *q = calloc((size_t)(m - n + 1), sizeof *q);
    uint32_t *r = calloc((size_t)(n), sizeof *r);
    if (!q || !r) {
        free(q), free(r);
        return 0;
    }
    if (n == 1) { // one limb: short division
        uint64_t rem = 0;
        for (int i = m - 1; i >= 0; i--) {
            uint64_t cur = rem << 32 | u->d[i];
            q[i] = (uint32_t)(cur / v->d[0]), rem = cur % v->d[0];
        }
        r[0] = (uint32_t)rem;
        *qout = q, *qn = m, *rout = r, *rn = 1;
        return 1;
    }

    // Normalize: both shifted left by s
    int s = __builtin_clz(v->d[n - 1]);
    uint32_t *vn = malloc((size_t)n * sizeof *vn),
             *un = malloc((size_t)(m + 1) * sizeof *un);
    if (!vn || !un) {
        free(q), free(r), free(vn), free(un);
        return 0;
    }
    for (int i = n - 1; i > 0; i--) {
        vn[i] = (v->d[i] << s) |
                (s ? (uint32_t)((uint64_t)v->d[i - 1] >> (32 - s)) : 0);
    }
    vn[0] = v->d[0] << s;
    un[m] = s ? (uint32_t)((uint64_t)u->d[m - 1] >> (32 - s)) : 0;
    for (int i = m - 1; i > 0; i--) {
        un[i] = (u->d[i] << s) |
                (s ? (uint32_t)((uint64_t)u->d[i - 1] >> (32 - s)) : 0);
    }
    un[0] = u->d[0] << s;

    // Find each digit of the quotient, from the top
    for (int j = m - n; j >= 0; j--) {
        uint64_t num = (uint64_t)un[j + n] << 32 | un[j + n - 1];
        uint64_t qhat = num / vn[n - 1], rhat = num % vn[n - 1];
        while (qhat >> 32 || qhat * vn[n - 2] > (rhat << 32 | un[j + n - 2])) {
            qhat--, rhat += vn[n - 1];
            if (rhat >> 32) {
                break;
            }
        }

        // Subtract qhat times the divisor
        int64_t borrow = 0;
        uint64_t carry = 0;
        for (int i = 0; i < n; i++) { // un[j..j+n] -= qhat * vn
            uint64_t p = qhat * vn[i] + carry;
            carry = p >> 32;
            int64_t t = (int64_t)un[i + j] - borrow - (int64_t)(uint32_t)p;
            un[i + j] = (uint32_t)t;
            borrow = t < 0;
        }
        int64_t t = (int64_t)un[j + n] - borrow - (int64_t)carry;
        un[j + n] = (uint32_t)t;
        q[j] = (uint32_t)qhat;
        if (t < 0) { // one too many: added back
            q[j]--;
            uint64_t c = 0;
            for (int i = 0; i < n; i++) {
                uint64_t sum = (uint64_t)un[i + j] + vn[i] + c;
                un[i + j] = (uint32_t)sum, c = sum >> 32;
            }
            un[j + n] += (uint32_t)c;
        }
    }

    // Shift the remainder back
    for (int i = 0; i < n; i++) {
        r[i] = (un[i] >> s) |
               (s ? (uint32_t)((uint64_t)un[i + 1] << (32 - s)) : 0);
    }
    free(vn), free(un);
    *qout = q, *qn = m - n + 1, *rout = r, *rn = n;
    return 1;
}

// Truncated toward zero; the remainder has m's sign.
int BN_div(BIGNUM *dv, BIGNUM *rem, const BIGNUM *m, const BIGNUM *d,
           BN_CTX *ctx) {
    (void)ctx;
    if (!d->top) {
        return 0;
    }

    // Divide the magnitudes
    uint32_t *q, *r;
    int qn, rn, mneg = m->neg, dneg = d->neg;
    if (!udivmod(m, d, &q, &qn, &r, &rn)) {
        return 0;
    }

    // Give the quotient its sign
    if (dv) {
        free(dv->d);
        dv->d = q, dv->cap = qn ? qn : 1, dv->top = qn, dv->neg = mneg ^ dneg;
        norm(dv);
    } else {
        free(q);
    }

    // Give the remainder the dividend's sign
    if (rem) {
        free(rem->d);
        rem->d = r, rem->cap = rn ? rn : 1, rem->top = rn, rem->neg = mneg;
        norm(rem);
    } else {
        free(r);
    }
    return 1;
}

int BN_mod(BIGNUM *rem, const BIGNUM *a, const BIGNUM *m, BN_CTX *ctx) {
    return BN_div(NULL, rem, a, m, ctx);
}

BN_ULONG BN_div_word(BIGNUM *a, BN_ULONG w) {
    if (!w) {
        return (BN_ULONG)-1;
    }
    BIGNUM d = {0}, r = {0};
    if (!BN_set_word(&d, w) || !BN_div(a, &r, a, &d, NULL)) {
        free(d.d), free(r.d);
        return (BN_ULONG)-1;
    }
    BN_ULONG rv = BN_get_word(&r);
    free(d.d), free(r.d);
    return rv;
}

int BN_exp(BIGNUM *r, const BIGNUM *a, const BIGNUM *p, BN_CTX *ctx) {
    BIGNUM *base = BN_dup(a), *acc = BN_new();
    if (!base || !acc || !BN_one(acc)) {
        BN_free(base), BN_free(acc);
        return 0;
    }
    for (int i = 0, bits = BN_num_bits(p); i < bits;
         i++) { // square and multiply
        if (BN_is_bit_set(p, i) && !BN_mul(acc, acc, base, ctx)) {
            BN_free(base), BN_free(acc);
            return 0;
        }
        if (i + 1 < bits && !BN_mul(base, base, base, ctx)) {
            BN_free(base), BN_free(acc);
            return 0;
        }
    }
    int ok = BN_copy(r, acc) != NULL;
    BN_free(base), BN_free(acc);
    return ok;
}

int BN_rshift(BIGNUM *r, const BIGNUM *a, int n) {
    if (n < 0) {
        return 0;
    }
    int words = n / 32, bits = n % 32, top = a->top - words, neg = a->neg;
    if (top <= 0) {
        return BN_zero(r);
    }
    if (!grow(r, top)) {
        return 0;
    }
    for (int i = 0; i < top; i++) {
        uint64_t lo = a->d[i + words],
                 hi = i + words + 1 < a->top ? a->d[i + words + 1] : 0;
        r->d[i] = (uint32_t)((lo | hi << 32) >> bits);
    }
    r->top = top, r->neg = neg;
    norm(r);
    return 1;
}

int BN_rshift1(BIGNUM *r, const BIGNUM *a) { return BN_rshift(r, a, 1); }

int BN_lshift(BIGNUM *r, const BIGNUM *a, int n) {
    if (n < 0) {
        return 0;
    }
    int words = n / 32, bits = n % 32, top = a->top + words + 1, neg = a->neg,
        atop = a->top;
    if (!grow(r, top)) {
        return 0;
    }
    uint32_t *src = r == a ? r->d : a->d;
    for (int i = top - 1; i >= 0; i--) {
        int k = i - words;
        uint64_t hi = k >= 0 && k < atop ? src[k] : 0,
                 lo = k - 1 >= 0 && k - 1 < atop ? src[k - 1] : 0;
        r->d[i] = (uint32_t)((hi << bits | (bits ? lo >> (32 - bits) : 0)));
    }
    r->top = top, r->neg = neg;
    norm(r);
    return 1;
}

char *BN_bn2dec(const BIGNUM *a) {
    BIGNUM *t = BN_dup(a);
    size_t cap = (size_t)a->top * 10 + 3, n = 0;
    char *s = malloc(cap);
    if (!t || !s) {
        BN_free(t), free(s);
        return NULL;
    }

    // Write nine digits at a time, the lowest first
    do {
        BN_ULONG part = BN_div_word(t, 1000000000);
        for (int k = 0; k < 9 && (t->top || part); k++) {
            s[n++] = (char)('0' + part % 10), part /= 10;
        }
    } while (t->top);

    // Zero, and the sign
    if (!n) {
        s[n++] = '0';
    }
    if (a->neg) {
        s[n++] = '-';
    }

    // Then reverse them
    for (size_t i = 0; i < n / 2; i++) {
        char c = s[i];
        s[i] = s[n - 1 - i], s[n - 1 - i] = c;
    }
    s[n] = 0;
    BN_free(t);
    return s;
}

char *BN_bn2hex(const BIGNUM *a) {
    static const char hex[] = "0123456789ABCDEF";
    char *s = malloc((size_t)a->top * 8 + 3), *p = s;
    if (!s) {
        return NULL;
    }
    if (a->neg) {
        *p++ = '-';
    }
    if (!a->top) {
        *p++ = '0';
    }
    int started = 0;
    for (int i = a->top - 1; i >= 0; i--) {
        for (int b = 24; b >= 0;
             b -= 8) { // byte by byte, as OpenSSL: "0A", not "A"
            unsigned v = a->d[i] >> b & 0xff;
            if (!started && !v) {
                continue;
            }
            started = 1;
            *p++ = hex[v >> 4], *p++ = hex[v & 15];
        }
    }
    *p = 0;
    return s;
}

int BN_dec2bn(BIGNUM **a, const char *s) {
    // Read the sign and the digits
    int neg = *s == '-', n = 0;
    s += neg;
    while (s[n] >= '0' && s[n] <= '9') {
        n++;
    }
    if (!n) {
        return 0;
    }
    if (!*a && !(*a = BN_new())) {
        return 0;
    }

    // Times 10, plus each digit
    BN_zero(*a);
    for (int i = 0; i < n; i++) {
        if (!BN_mul_word(*a, 10) || !BN_add_word(*a, (BN_ULONG)(s[i] - '0'))) {
            return 0;
        }
    }
    BN_set_negative(*a, neg);
    return n + neg;
}

unsigned long ERR_get_error(void) { return 0; }
const char *ERR_reason_error_string(unsigned long e) {
    (void)e;
    return "out of memory";
}
