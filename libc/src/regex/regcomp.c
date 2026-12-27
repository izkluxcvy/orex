#include <limits.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include "regex_impl.h"

#define MAX_PROG 65536

enum {
    N_CHAR,
    N_ANY,
    N_SET,
    N_BOL,
    N_EOL,
    N_WORD,
    N_BREF,
    N_GROUP,
    N_CAT,
    N_ALT,
    N_REP,
    N_EMPTY
};

struct node {
    int type;
    int x, min, max;
    struct node *a, *b;
};

struct parser {
    const char *p, *end;
    int flags, err, nsub, has_bref;
    int open[10];
    int closed[10];
    struct node *nodes;
    size_t nnodes, cap;
    struct set *sets;
    int nsets, setcap;
};

static struct node *node(struct parser *ps, int type) {
    if (ps->nnodes == ps->cap) {
        size_t n = 256;
        struct node *blk = calloc(n + 1, sizeof(*blk));
        if (!blk) {
            ps->err = REG_ESPACE;
            return nullptr;
        }
        blk[0].b = ps->nodes;
        ps->nodes = blk;
        ps->nnodes = 1;
        ps->cap = n + 1;
    }
    struct node *nd = &ps->nodes[ps->nnodes++];
    nd->type = type;
    return nd;
}

static void free_nodes(struct node *blk) {
    while (blk) {
        struct node *next = blk[0].b;
        free(blk);
        blk = next;
    }
}

static struct node *pair(struct parser *ps, int type, struct node *a,
                         struct node *b) {
    if (!a) {
        return b;
    }
    if (!b) {
        return a;
    }
    struct node *n = node(ps, type);
    if (n) {
        n->a = a;
        n->b = b;
    }
    return n;
}

static uint32_t pchar(struct parser *ps) {
    uint32_t c;
    size_t k = __re_char(ps->p, 0, (size_t)(ps->end - ps->p), &c);
    ps->p += k;
    return c;
}

static int more(struct parser *ps) { return ps->p < ps->end; }

/*
 * bracket expressions
 */

static int add_range(struct set *set, uint32_t lo, uint32_t hi) {
    struct range *r =
        realloc(set->ranges, (size_t)(set->nranges + 1) * sizeof(*r));
    if (!r) {
        return REG_ESPACE;
    }
    set->ranges = r;
    set->ranges[set->nranges++] = (struct range){lo, hi};
    return 0;
}

static long element(struct parser *ps, char kind) {
    const char *close = ps->p + 1;
    while (close + 1 < ps->end && !(close[0] == kind && close[1] == ']')) {
        close++;
    }
    if (close + 1 >= ps->end) {
        ps->err = REG_EBRACK;
        return -1;
    }
    ps->p++;
    uint32_t c = pchar(ps);
    if (ps->p != close) {
        ps->err = REG_ECOLLATE;
        return -1;
    }
    ps->p = close + 2;
    return c;
}

static struct node *bracket(struct parser *ps) {
    if (ps->nsets == ps->setcap) {
        int cap = ps->setcap ? 2 * ps->setcap : 8;
        struct set *s = realloc(ps->sets, (size_t)cap * sizeof(*s));
        if (!s) {
            ps->err = REG_ESPACE;
            return nullptr;
        }
        ps->sets = s;
        ps->setcap = cap;
    }
    struct set *set = &ps->sets[ps->nsets];
    memset(set, 0, sizeof(*set));
    ps->nsets++;
    if (more(ps) && *ps->p == '^') {
        set->neg = 1;
        ps->p++;
    }
    for (int first = 1;; first = 0) {
        if (!more(ps)) {
            ps->err = REG_EBRACK;
            return nullptr;
        }
        if (*ps->p == ']' && !first) {
            ps->p++;
            break;
        }
        long lo;
        // [[:alpha:]]
        if (*ps->p == '[' && ps->p + 1 < ps->end && ps->p[1] == ':') {
            const char *name = ps->p + 2;
            const char *close = name;
            while (close + 1 < ps->end &&
                   !(close[0] == ':' && close[1] == ']')) {
                close++;
            }
            char n[16];
            if (close + 1 >= ps->end) {
                ps->err = REG_EBRACK;
                return nullptr;
            }
            if ((size_t)(close - name) >= sizeof(n)) {
                ps->err = REG_ECTYPE;
                return nullptr;
            }
            memcpy(n, name, (size_t)(close - name));
            n[close - name] = '\0';
            wctype_t t = wctype(n);
            if (!t || set->ncls == 12) {
                ps->err = REG_ECTYPE;
                return nullptr;
            }
            set->cls[set->ncls++] = t;
            ps->p = close + 2;
            if (more(ps) && *ps->p == '-' && ps->p + 1 < ps->end &&
                ps->p[1] != ']') {
                ps->err = REG_ERANGE;
                return nullptr;
            }
            continue;
        }

        // [a] or [a-z]
        if (*ps->p == '[' && ps->p + 1 < ps->end &&
            (ps->p[1] == '.' || ps->p[1] == '=')) {
            char kind = ps->p[1];
            lo = element(ps, kind);
            if (lo < 0) {
                return nullptr;
            }
            if (kind == '=') {
                if ((ps->err = add_range(set, (uint32_t)lo, (uint32_t)lo))) {
                    return nullptr;
                }
                continue;
            }
        } else {
            lo = pchar(ps);
        }
        long hi = lo;
        if (ps->p + 1 < ps->end && *ps->p == '-' && ps->p[1] != ']') {
            ps->p++;
            if (*ps->p == '[' && ps->p + 1 < ps->end && ps->p[1] == '.') {
                // [a-[.z.]]
                ps->p++;
                hi = element(ps, '.');
                if (hi < 0) {
                    return nullptr;
                }
            } else if (*ps->p == '[' && ps->p + 1 < ps->end &&
                       (ps->p[1] == ':' || ps->p[1] == '=')) {
                // [a-[:alpha:]] or [a-[=z=]]
                ps->err = REG_ERANGE;
                return nullptr;
            } else {
                // [a-z]
                hi = pchar(ps);
            }
            if (hi < lo) {
                ps->err = REG_ERANGE;
                return nullptr;
            }
        }
        if ((ps->err = add_range(set, (uint32_t)lo, (uint32_t)hi))) {
            return nullptr;
        }
    }

    // ascii table
    int icase = !!(ps->flags & REG_ICASE);
    int neg = set->neg;
    set->neg = 0;
    set->ready = 0;
    for (uint32_t c = 0; c < 128; c++) {
        int hit = __re_set_match(set, c, icase) != neg;
        if (c == '\n' && neg && (ps->flags & REG_NEWLINE)) {
            hit = 0;
        }
        if (hit) {
            set->ascii[c >> 6] |= 1ULL << (c & 63);
        }
    }
    set->neg = neg;
    set->ready = 1;
    struct node *n = node(ps, N_SET);
    if (n) {
        n->x = ps->nsets - 1;
    }
    return n;
}

/*
 * grammar
 */

static struct node *ere_alt(struct parser *ps, int depth);
static struct node *bre(struct parser *ps, int depth);

static struct node *literal(struct parser *ps, uint32_t c) {
    struct node *n = node(ps, N_CHAR);
    if (n) {
        n->x = (int)c;
    }
    return n;
}

// {m}, {m,}, {m,n}
static int interval(struct parser *ps, int *min, int *max, int bre_) {
    long m = -1, n;
    if (more(ps) && *ps->p >= '0' && *ps->p <= '9') {
        m = 0;
        while (more(ps) && *ps->p >= '0' && *ps->p <= '9') {
            m = m * 10 + (*ps->p++ - '0');
            if (m > RE_DUP_MAX) {
                return REG_BADBR;
            }
        }
    }
    n = m;
    if (more(ps) && *ps->p == ',') {
        ps->p++;
        n = -1;
        if (more(ps) && *ps->p >= '0' && *ps->p <= '9') {
            n = 0;
            while (more(ps) && *ps->p >= '0' && *ps->p <= '9') {
                n = n * 10 + (*ps->p++ - '0');
                if (n > RE_DUP_MAX) {
                    return REG_BADBR;
                }
            }
        }
        if (m < 0) {
            m = 0; // {,n}
        }
    }
    if (m < 0) {
        return REG_BADBR;
    }
    if (bre_) {
        if (ps->p + 1 >= ps->end || ps->p[0] != '\\' || ps->p[1] != '}') {
            return ps->p + 1 >= ps->end ? REG_EBRACE : REG_BADBR;
        }
        ps->p += 2;
    } else {
        if (!more(ps) || *ps->p != '}') {
            return more(ps) ? REG_BADBR : REG_EBRACE;
        }
        ps->p++;
    }
    if (n >= 0 && n < m) {
        return REG_BADBR;
    }
    *min = (int)m;
    *max = (int)n;
    return 0;
}

static struct node *repeat(struct parser *ps, struct node *a, int min, int max,
                           int minimal) {
    struct node *n = node(ps, N_REP);
    if (n) {
        n->a = a;
        n->min = min;
        n->max = max;
        n->x = minimal;
    }
    return n;
}

static struct node *backref(struct parser *ps, int k) {
    if (k > ps->nsub || !ps->closed[k]) {
        ps->err = REG_ESUBREG;
        return nullptr;
    }
    ps->has_bref = 1;
    struct node *n = node(ps, N_BREF);
    if (n) {
        n->x = k;
    }
    return n;
}

static struct node *group(struct parser *ps,
                          struct node *(*inner)(struct parser *, int),
                          int depth) {
    int k = ++ps->nsub;
    if (k < 10) {
        ps->open[k] = 1;
    }
    struct node *g = node(ps, N_GROUP);
    if (!g) {
        return nullptr;
    }
    g->x = k;
    g->a = inner(ps, depth + 1);
    if (k < 10) {
        ps->closed[k] = 1;
    }
    return ps->err ? nullptr : g;
}

static struct node *word_assert(struct parser *ps) {
    static const struct {
        const char *text;
        char kind;
    } forms[] = {{"[[:<:]]", '<'}, {"[[:>:]]", '>'}, {"\\<", '<'},
                 {"\\>", '>'},     {"\\b", 'b'},     {"\\B", 'B'}};
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); i++) {
        size_t len = strlen(forms[i].text);
        if ((size_t)(ps->end - ps->p) >= len &&
            !memcmp(ps->p, forms[i].text, len)) {
            ps->p += len;
            struct node *n = node(ps, N_WORD);
            if (n) {
                n->x = forms[i].kind;
            }
            return n;
        }
    }
    return nullptr;
}

/*
 * ERE
 */

static struct node *ere_atom(struct parser *ps, int depth) {
    char c = *ps->p;
    struct node *w = word_assert(ps);
    if (w || ps->err) {
        return w;
    }

    switch (c) {
    case '(': {
        ps->p++;
        struct node *g = group(ps, ere_alt, depth);
        if (ps->err) {
            return nullptr;
        }
        if (!more(ps) || *ps->p != ')') {
            ps->err = REG_EPAREN;
            return nullptr;
        }
        ps->p++;
        if (!g->a) {
            g->a = node(ps, N_EMPTY);
        }
        return g;
    }
    case '.':
        ps->p++;
        return node(ps, N_ANY);
    case '[':
        ps->p++;
        return bracket(ps);
    case '^':
        ps->p++;
        return node(ps, N_BOL);
    case '$':
        ps->p++;
        return node(ps, N_EOL);
    case '\\':
        if (ps->p + 1 >= ps->end) {
            ps->err = REG_EESCAPE;
            return nullptr;
        }
        ps->p++;
        if (*ps->p >= '1' && *ps->p <= '9') {
            return backref(ps, *ps->p++ - '0');
        }
        return literal(ps, pchar(ps));
    case '*':
    case '+':
    case '?':
        ps->err = REG_BADRPT; // nothing to repeat
        return nullptr;
    case '{':
        if (ps->p + 1 < ps->end &&
            ((ps->p[1] >= '0' && ps->p[1] <= '9') || ps->p[1] == ',')) {
            ps->err = REG_BADRPT;
            return nullptr;
        }
        ps->p++;
        return literal(ps, '{');
    }
    return literal(ps, pchar(ps));
}

static struct node *ere_cat(struct parser *ps, int depth) {
    struct node *all = nullptr;
    while (more(ps) && *ps->p != '|' && !(*ps->p == ')' && depth)) {
        struct node *a = ere_atom(ps, depth);
        if (ps->err) {
            return nullptr;
        }
        while (1) {
            int min, max;
            if (!more(ps)) {
                break;
            }
            char c = *ps->p;
            if (c == '*' || c == '+' || c == '?') {
                ps->p++;
                min = c == '+' ? 1 : 0;
                max = c == '?' ? 1 : -1;
            } else if (c == '{' && ps->p + 1 < ps->end &&
                       ((ps->p[1] >= '0' && ps->p[1] <= '9') ||
                        ps->p[1] == ',')) {
                ps->p++;
                if ((ps->err = interval(ps, &min, &max, 0))) {
                    return nullptr;
                }
            } else {
                break;
            }
            if (a->type == N_BOL || a->type == N_EOL || a->type == N_WORD) {
                ps->err = REG_BADRPT;
                return nullptr;
            }
            int minimal = !!(ps->flags & REG_MINIMAL);
            if (more(ps) && *ps->p == '?') {
                ps->p++;
                minimal = !minimal;
            }
            a = repeat(ps, a, min, max, minimal);
        }
        all = pair(ps, N_CAT, all, a);
    }
    return all ? all : node(ps, N_EMPTY);
}

static struct node *ere_alt(struct parser *ps, int depth) {
    struct node *a = ere_cat(ps, depth);
    while (!ps->err && more(ps) && *ps->p == '|') {
        ps->p++;
        struct node *b = ere_cat(ps, depth);
        struct node *n = node(ps, N_ALT);
        if (!n) {
            return nullptr;
        }
        n->a = a;
        n->b = b;
        a = n;
    }
    return ps->err ? nullptr : a;
}

/*
 * BRE
 */

static struct node *bre(struct parser *ps, int depth) {
    struct node *all = nullptr;
    const char *start = ps->p;
    const char *star_ok = start;
    while (more(ps)) {
        if (depth && ps->p + 1 < ps->end && ps->p[0] == '\\' &&
            ps->p[1] == ')') {
            break;
        }
        struct node *a = nullptr;
        char c = *ps->p;
        // ^
        if (c == '^' && ps->p == start) {
            ps->p++;
            all = pair(ps, N_CAT, all, node(ps, N_BOL));
            star_ok = ps->p;
            continue;
        }

        // $
        if (c == '$' &&
            (ps->p + 1 == ps->end || (depth && ps->end - ps->p >= 3 &&
                                      ps->p[1] == '\\' && ps->p[2] == ')'))) {
            ps->p++;
            all = pair(ps, N_CAT, all, node(ps, N_EOL));
            continue;
        }

        struct node *w = word_assert(ps);
        if (w || ps->err) {
            all = pair(ps, N_CAT, all, w);
            star_ok = ps->p;
            continue;
        }
        if (c == '*' && (ps->p == start || ps->p == star_ok)) {
            ps->p++;
            a = literal(ps, '*');
        } else if (c == '.') {
            ps->p++;
            a = node(ps, N_ANY);
        } else if (c == '[') {
            ps->p++;
            a = bracket(ps);
        } else if (c == '\\') {
            if (ps->p + 1 >= ps->end) {
                ps->err = REG_EESCAPE;
                return nullptr;
            }
            char d = ps->p[1];
            if (d == '(') {
                ps->p += 2;
                a = group(ps, bre, depth);
                if (ps->err) {
                    return nullptr;
                }
                if (ps->p + 1 >= ps->end || ps->p[0] != '\\' ||
                    ps->p[1] != ')') {
                    ps->err = REG_EPAREN;
                    return nullptr;
                }
                ps->p += 2;
                if (!a->a) {
                    a->a = node(ps, N_EMPTY);
                }
            } else if (d == ')') {
                ps->err = REG_EPAREN;
                return nullptr;
            } else if (d == '{') {
                ps->err = REG_BADRPT;
                return nullptr;
            } else if (d >= '1' && d <= '9') {
                ps->p += 2;
                a = backref(ps, d - '0');
            } else if (d == '|') {
                ps->p += 2;
                struct node *rest = bre(ps, depth);
                struct node *alt = node(ps, N_ALT);
                if (ps->err || !alt) {
                    return nullptr;
                }
                alt->a = all ? all : node(ps, N_EMPTY);
                alt->b = rest ? rest : node(ps, N_EMPTY);
                return alt;
            } else if (d == '+' || d == '?') {
                ps->err = REG_BADRPT;
                return nullptr;
            } else {
                ps->p++;
                a = literal(ps, pchar(ps));
            }
        } else {
            a = literal(ps, pchar(ps));
        }
        if (ps->err) {
            return nullptr;
        }

        // repeat
        while (1) {
            int min, max;
            if (more(ps) && *ps->p == '*') {
                ps->p++;
                min = 0;
                max = -1;
            } else if (ps->p + 1 < ps->end && ps->p[0] == '\\' &&
                       (ps->p[1] == '+' || ps->p[1] == '?')) {
                min = ps->p[1] == '+';
                max = ps->p[1] == '+' ? -1 : 1;
                ps->p += 2;
            } else if (ps->p + 1 < ps->end && ps->p[0] == '\\' &&
                       ps->p[1] == '{') {
                ps->p += 2;
                if ((ps->err = interval(ps, &min, &max, 1))) {
                    return nullptr;
                }
            } else {
                break;
            }
            a = repeat(ps, a, min, max, !!(ps->flags & REG_MINIMAL));
        }
        all = pair(ps, N_CAT, all, a);
    }
    return all;
}

/*
 * compile
 */

struct emitter {
    struct inst *prog;
    int n, cap, err, flags;
    int base, nmarks;
    int has_min;
};

static int emit(struct emitter *e, int op, int x, int y) {
    if (e->n == e->cap) {
        if (e->cap >= MAX_PROG) {
            e->err = REG_ESPACE;
            return -1;
        }
        int cap = e->cap ? 2 * e->cap : 64;
        struct inst *p = realloc(e->prog, (size_t)cap * sizeof(*p));
        if (!p) {
            e->err = REG_ESPACE;
            return -1;
        }
        e->prog = p;
        e->cap = cap;
    }
    e->prog[e->n] = (struct inst){op, x, y};
    return e->n++;
}

static void gen(struct emitter *e, const struct node *n) {
    if (!n || e->err) {
        return;
    }
    switch (n->type) {
    case N_CHAR:
        emit(e, O_CHAR, n->x, 0);
        break;
    case N_ANY:
        emit(e, e->flags & REG_NEWLINE ? O_ANYNL : O_ANY, 0, 0);
        break;
    case N_SET:
        emit(e, O_SET, n->x, 0);
        break;
    case N_BOL:
        emit(e, O_BOL, 0, 0);
        break;
    case N_EOL:
        emit(e, O_EOL, 0, 0);
        break;
    case N_WORD:
        emit(e, O_WORD, n->x, 0);
        break;
    case N_BREF:
        emit(e, O_BREF, n->x, 0);
        break;
    case N_EMPTY:
        break;
    case N_GROUP:
        emit(e, O_SAVE, 2 * n->x, 0);
        gen(e, n->a);
        emit(e, O_SAVE, 2 * n->x + 1, 0);
        break;
    case N_CAT:
        gen(e, n->a);
        gen(e, n->b);
        break;
    case N_ALT: {
        int split = emit(e, O_SPLIT, 0, 0);
        gen(e, n->a);
        int jmp = emit(e, O_JMP, 0, 0);
        if (e->err) {
            return;
        }
        e->prog[split].x = split + 1;
        e->prog[split].y = e->n;
        gen(e, n->b);
        if (!e->err) {
            e->prog[jmp].x = e->n;
        }
        break;
    }
    case N_REP: {
        int lazy = n->x;
        e->has_min |= lazy;
        if (n->max < 0) {
            for (int i = 0; i < n->min; i++) {
                gen(e, n->a);
            }
            int split = n->min ? -1 : emit(e, O_SPLIT, 0, 0);
            int body = e->n;
            gen(e, n->a);
            int loop = emit(e, lazy ? O_LOOPMIN : O_LOOP, body, 0);
            if (!e->err) {
                e->prog[loop].y = e->n;
                if (split >= 0) {
                    e->prog[split].x = lazy ? e->n : body;
                    e->prog[split].y = lazy ? body : e->n;
                }
            }
            break;
        }

        for (int i = 0; i < n->min; i++) {
            gen(e, n->a);
        }
        int splits[RE_DUP_MAX + 1];
        int k = 0;
        for (int i = n->min; i < n->max && !e->err; i++) {
            splits[k++] = emit(e, O_SPLIT, 0, 0);
            int only = i == 0;
            int reg = only ? 0 : e->base + e->nmarks++;
            if (!only) {
                emit(e, O_MARK, reg, 0);
            }
            gen(e, n->a);
            if (!only) {
                emit(e, O_NONEMPTY, reg, 0);
            }
        }
        for (int i = 0; i < k && !e->err; i++) {
            e->prog[splits[i]].x = lazy ? e->n : splits[i] + 1;
            e->prog[splits[i]].y = lazy ? splits[i] + 1 : e->n;
        }
        break;
    }
    }
}

int regcomp(regex_t *__restrict re, const char *__restrict pattern,
            int cflags) {
    struct parser ps = {
        .p = pattern, .end = pattern + strlen(pattern), .flags = cflags};
    struct node *root;
    if (cflags & REG_NOSPEC) {
        root = nullptr;
        while (more(&ps) && !ps.err) {
            root = pair(&ps, N_CAT, root, literal(&ps, pchar(&ps)));
        }
        if (!root) {
            root = node(&ps, N_EMPTY);
        }
    } else if (cflags & REG_EXTENDED) {
        root = ere_alt(&ps, 0);
    } else {
        root = bre(&ps, 0);
    }
    struct emitter e = {.flags = cflags, .base = 2 * (ps.nsub + 1)};
    if (!ps.err) {
        emit(&e, O_SAVE, 0, 0);
        gen(&e, root);
        emit(&e, O_SAVE, 1, 0);
        emit(&e, O_MATCH, 0, 0);
    }
    free_nodes(ps.nodes);
    int err = ps.err ? ps.err : e.err;
    struct re *r = err ? nullptr : malloc(sizeof(*r));
    if (!err && !r) {
        err = REG_ESPACE;
    }
    if (err) {
        for (int i = 0; i < ps.nsets; i++) {
            free(ps.sets[i].ranges);
        }
        free(ps.sets);
        free(e.prog);
        return err;
    }
    *r = (struct re){e.prog, e.n,         ps.sets,  ps.nsets, ps.nsub,
                     cflags, ps.has_bref, e.nmarks, e.has_min};
    re->re_nsub = (size_t)ps.nsub;
    re->__re = r;
    return 0;
}

void regfree(regex_t *re) {
    struct re *r = re->__re;
    if (!r) {
        return;
    }
    for (int i = 0; i < r->nsets; i++) {
        free(r->sets[i].ranges);
    }
    free(r->sets);
    free(r->prog);
    free(r);
    re->__re = nullptr;
}

size_t regerror(int err, const regex_t *__restrict re, char *__restrict buf,
                size_t size) {
    (void)re;
    static const char *const msgs[] = {
        "success",
        "no match",
        "invalid regular expression",
        "invalid collating element",
        "invalid character class",
        "trailing backslash",
        "invalid back-reference",
        "brackets [ ] not balanced",
        "parentheses ( ) not balanced",
        "braces { } not balanced",
        "invalid contents of { }",
        "invalid range end",
        "out of memory",
        "nothing to repeat",
    };
    const char *m = err >= 0 && err < (int)(sizeof(msgs) / sizeof(msgs[0]))
                        ? msgs[err]
                        : "unknown error";
    size_t n = strlen(m) + 1;
    if (size) {
        size_t k = n < size ? n : size;
        memcpy(buf, m, k - 1);
        buf[k - 1] = '\0';
    }
    return n;
}

/*
 * shared with regexec.c
 */

size_t __re_mbchar(const char *s, size_t n, uint32_t *c) {
    mbstate_t st = {0};
    wchar_t wc;
    size_t k = mbrtowc(&wc, s, n, &st);
    if (k == (size_t)-1 || k == (size_t)-2 || !k) {
        *c = 0xdc00 + (unsigned char)*s;
        return 1;
    }
    *c = (uint32_t)wc;
    return k;
}

static int raw_match(const struct set *st, uint32_t c) {
    for (int i = 0; i < st->nranges; i++) {
        if (c >= st->ranges[i].lo && c <= st->ranges[i].hi) {
            return 1;
        }
    }
    for (int i = 0; i < st->ncls; i++) {
        if (iswctype(c, st->cls[i])) {
            return 1;
        }
    }
    return 0;
}

int __re_set_match(const struct set *st, uint32_t c, int icase) {
    if (c < 128 && st->ready) {
        return (int)((st->ascii[c >> 6] >> (c & 63)) & 1);
    }
    int hit =
        raw_match(st, c) ||
        (icase && (raw_match(st, towlower(c)) || raw_match(st, towupper(c))));
    return hit != st->neg;
}
