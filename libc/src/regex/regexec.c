#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "regex_impl.h"

#define BUDGET 20000000
struct ctx {
    const struct re *r;
    const char *s;
    size_t n;
    int eflags, icase;
};

static int at_bol(const struct ctx *c, size_t pos) {
    return (pos == 0 && !(c->eflags & REG_NOTBOL)) ||
           (pos > 0 && (c->r->flags & REG_NEWLINE) && c->s[pos - 1] == '\n');
}

static int at_eol(const struct ctx *c, size_t pos) {
    return (pos == c->n && !(c->eflags & REG_NOTEOL)) ||
           (pos < c->n && (c->r->flags & REG_NEWLINE) && c->s[pos] == '\n');
}

static int word_at(const struct ctx *c, size_t pos) {
    if (pos >= c->n) {
        return 0;
    }
    unsigned char b = (unsigned char)c->s[pos];
    return b == '_' || b >= 0x80 || iswalnum(b);
}

static int holds(const struct ctx *c, const struct inst *in, size_t pos) {
    if (in->op == O_BOL) {
        return at_bol(c, pos);
    }
    if (in->op == O_EOL) {
        return at_eol(c, pos);
    }
    int before = pos > 0 && word_at(c, pos - 1);
    int after = word_at(c, pos);
    switch (in->x) {
    case '<':
        return !before && after;
    case '>':
        return before && !after;
    case 'b':
        return before != after;
    }
    return before == after; // 'B'
}

static int takes(const struct ctx *c, const struct inst *in, uint32_t ch) {
    switch (in->op) {
    case O_CHAR:
        return ch == (uint32_t)in->x ||
               (c->icase && towlower(ch) == towlower((uint32_t)in->x));
    case O_ANY:
        return 1;
    case O_ANYNL:
        return ch != '\n';
    case O_SET:
        return __re_set_match(&c->r->sets[in->x], ch, c->icase);
    }
    return 0;
}

/*
 * leftmost longest
 */

struct list {
    int *pc;
    size_t *start;
    int n;
};

struct sim {
    const struct ctx *c;
    unsigned *mark;
    unsigned gen;
    int *stack;
    int found;
    size_t so, eo;
};

static void add(struct sim *sm, struct list *l, int pc0, size_t start,
                size_t pos) {
    const struct inst *prog = sm->c->r->prog;
    int sp = 0;
    sm->stack[sp++] = pc0;
    while (sp) {
        int pc = sm->stack[--sp];
        if (sm->mark[pc] == sm->gen) {
            continue;
        }
        sm->mark[pc] = sm->gen;
        const struct inst *in = &prog[pc];
        switch (in->op) {
        case O_JMP:
            sm->stack[sp++] = in->x;
            break;
        case O_SPLIT:
        case O_LOOP:
        case O_LOOPMIN:
            sm->stack[sp++] = in->y;
            sm->stack[sp++] = in->x;
            break;
        case O_SAVE:
        case O_MARK:
        case O_NONEMPTY:
            sm->stack[sp++] = pc + 1;
            break;
        case O_BOL:
        case O_EOL:
        case O_WORD:
            if (holds(sm->c, in, pos)) {
                sm->stack[sp++] = pc + 1;
            }
            break;
        case O_MATCH:
            if (!sm->found || start < sm->so ||
                (start == sm->so && pos > sm->eo)) {
                sm->found = 1;
                sm->so = start;
                sm->eo = pos;
            }
            break;
        default:
            l->pc[l->n] = pc;
            l->start[l->n++] = start;
        }
    }
}

static int longest(const struct ctx *c, size_t *so, size_t *eo) {
    int n = c->r->n;
    struct sim sm = {.c = c};
    struct list a = {0}, b = {0};
    sm.mark = calloc((size_t)n, sizeof(*sm.mark));
    sm.stack = malloc((size_t)(2 * n + 2) * sizeof(*sm.stack));
    a.pc = malloc((size_t)n * sizeof(*a.pc));
    b.pc = malloc((size_t)n * sizeof(*b.pc));
    a.start = malloc((size_t)n * sizeof(*a.start));
    b.start = malloc((size_t)n * sizeof(*b.start));
    int r = -1;
    if (!sm.mark || !sm.stack || !a.pc || !b.pc || !a.start || !b.start) {
        goto out;
    }
    struct list *cur = &a, *next = &b;
    size_t pos = 0;
    sm.gen = 1;
    add(&sm, cur, 0, 0, 0);
    while (pos < c->n && (c->n || !sm.found)) {
        uint32_t ch;
        size_t k = __re_char(c->s, pos, c->n, &ch);
        size_t npos = pos + k;
        sm.gen++;
        next->n = 0;
        for (int i = 0; i < cur->n; i++) {
            if (sm.found && cur->start[i] > sm.so) {
                continue;
            }
            if (takes(c, &c->r->prog[cur->pc[i]], ch)) {
                add(&sm, next, cur->pc[i] + 1, cur->start[i], npos);
            }
        }
        if (!sm.found) {
            add(&sm, next, 0, npos, npos);
        }
        struct list *t = cur;
        cur = next;
        next = t;
        pos = npos;
    }
    r = sm.found;
    *so = sm.so;
    *eo = sm.eo;

out:
    free(sm.mark);
    free(sm.stack);
    free(a.pc);
    free(b.pc);
    free(a.start);
    free(b.start);
    return r;
}

/*
 * groups
 */

struct tlist {
    int *pc;
    long *caps;
    int n;
};

struct psim {
    const struct ctx *c;
    unsigned *mark;
    unsigned gen;
    int nslots;
    long *work;
    long *stack;
    int done;
    long *result;
    size_t eo;
    int open_end;
    int cut;
};

static void padd(struct psim *ps, struct tlist *l, int pc0, size_t pos) {
    const struct inst *prog = ps->c->r->prog;
    long sp = 0;
    ps->stack[sp++] = pc0;
    while (sp) {
        long v = ps->stack[--sp];
        if (v < 0) {
            ps->work[-v - 1] = ps->stack[--sp];
            continue;
        }
        int pc = (int)v;
        if (ps->mark[pc] == ps->gen) {
            continue;
        }
        ps->mark[pc] = ps->gen;
        const struct inst *in = &prog[pc];
        switch (in->op) {
        case O_JMP:
            ps->stack[sp++] = in->x;
            break;
        case O_SPLIT:
        case O_LOOP:
            ps->stack[sp++] = in->y;
            ps->stack[sp++] = in->x;
            break;
        case O_LOOPMIN:
            ps->stack[sp++] = in->x;
            ps->stack[sp++] = in->y;
            break;
        case O_SAVE:
        case O_MARK:
            if (in->x < ps->nslots) {
                ps->stack[sp++] = ps->work[in->x];
                ps->stack[sp++] = -(long)in->x - 1;
                ps->work[in->x] = (long)pos;
            }
            ps->stack[sp++] = pc + 1;
            break;
        case O_NONEMPTY:
            if (ps->work[in->x] != (long)pos) {
                ps->stack[sp++] = pc + 1;
            }
            break;
        case O_BOL:
        case O_EOL:
        case O_WORD:
            if (holds(ps->c, in, pos)) {
                ps->stack[sp++] = pc + 1;
            }
            break;
        case O_MATCH:
            if (ps->open_end) {
                ps->done = 1;
                ps->cut = 1;
                ps->eo = pos;
                memcpy(ps->result, ps->work, (size_t)ps->nslots * sizeof(long));
                sp = 0;
            } else if (pos == ps->eo && !ps->done) {
                ps->done = 1;
                memcpy(ps->result, ps->work, (size_t)ps->nslots * sizeof(long));
            }
            break;
        default:
            l->pc[l->n] = pc;
            memcpy(l->caps + (size_t)l->n * (size_t)ps->nslots, ps->work,
                   (size_t)ps->nslots * sizeof(long));
            l->n++;
        }
    }
}

static int place_groups(const struct ctx *c, size_t so, size_t *eo,
                        int open_end, long *caps, int nslots) {
    int n = c->r->n;
    struct psim ps = {.c = c,
                      .nslots = nslots,
                      .result = caps,
                      .eo = *eo,
                      .open_end = open_end};
    struct tlist a = {0}, b = {0};
    ps.mark = calloc((size_t)n, sizeof(*ps.mark));
    ps.work = malloc((size_t)nslots * sizeof(long));
    ps.stack = malloc((size_t)(4 * n + 4) * sizeof(long));
    a.pc = malloc((size_t)n * sizeof(int));
    b.pc = malloc((size_t)n * sizeof(int));
    a.caps = malloc((size_t)n * (size_t)nslots * sizeof(long));
    b.caps = malloc((size_t)n * (size_t)nslots * sizeof(long));
    int r = -1;
    if (!ps.mark || !ps.work || !ps.stack || !a.pc || !b.pc || !a.caps ||
        !b.caps) {
        goto out;
    }
    for (int i = 0; i < nslots; i++) {
        ps.work[i] = -1;
    }
    struct tlist *cur = &a, *next = &b;
    size_t pos = so;
    ps.gen = 1;
    padd(&ps, cur, 0, so);
    size_t end = open_end ? c->n : *eo;
    while ((open_end || !ps.done) && pos < end && cur->n) {
        uint32_t ch;
        size_t k = __re_char(c->s, pos, c->n, &ch);
        size_t npos = pos + k;
        ps.gen++;
        ps.cut = 0;
        next->n = 0;
        for (int i = 0; i < cur->n && !(open_end ? ps.cut : ps.done); i++) {
            if (takes(c, &c->r->prog[cur->pc[i]], ch)) {
                memcpy(ps.work, cur->caps + (size_t)i * (size_t)nslots,
                       (size_t)nslots * sizeof(long));
                padd(&ps, next, cur->pc[i] + 1, npos);
            }
        }
        struct tlist *t = cur;
        cur = next;
        next = t;
        pos = npos;
    }
    r = ps.done;
    *eo = ps.eo;

out:
    free(ps.mark);
    free(ps.work);
    free(ps.stack);
    free(a.pc);
    free(b.pc);
    free(a.caps);
    free(b.caps);
    return r;
}

/*
 * backtracking, for backreferences
 */

struct frame {
    int pc; // -1: put value back in slot
    long pos;
    int slot;
};

struct bt {
    const struct ctx *c;
    struct frame *st;
    size_t sp, cap;
    long *caps;
    int nslots;
    long steps;
};

static int push(struct bt *b, struct frame f) {
    if (b->sp == b->cap) {
        size_t cap = b->cap ? 2 * b->cap : 256;
        struct frame *g = realloc(b->st, cap * sizeof(*g));
        if (!g) {
            return -1;
        }
        b->st = g;
        b->cap = cap;
    }
    b->st[b->sp++] = f;
    return 0;
}

static long bref(const struct ctx *c, const long *caps, int k, size_t pos) {
    long so = caps[2 * k];
    long eo = caps[2 * k + 1];
    if (so < 0 || eo < 0) {
        return -1;
    }
    size_t i = (size_t)so;
    size_t j = pos;
    while (i < (size_t)eo) {
        if (j >= c->n) {
            return -1;
        }
        uint32_t x, y;
        size_t a = __re_char(c->s, i, c->n, &x);
        size_t d = __re_char(c->s, j, c->n, &y);
        if (x != y && !(c->icase && towlower(x) == towlower(y))) {
            return -1;
        }
        i += a;
        j += d;
    }
    return (long)(j - pos);
}

static int backtrack(struct bt *b, size_t start, long target, long *best) {
    const struct ctx *c = b->c;
    const struct inst *prog = c->r->prog;
    b->sp = 0;
    *best = -1;
    if (push(b, (struct frame){0, (long)start, 0})) {
        return -1;
    }
    while (b->sp) {
        struct frame f = b->st[--b->sp];
        if (f.pc == -1) {
            b->caps[f.slot] = f.pos;
            continue;
        }
        int pc = f.pc;
        size_t pos = (size_t)f.pos;
        if (pc <= -2) {
            int l = -pc - 2;
            long *last = &b->caps[b->nslots + l];
            if (push(b, (struct frame){-1, *last, b->nslots + l})) {
                return -1;
            }
            *last = (long)pos;
            pc = prog[l].x;
        }
        while (1) {
            if (++b->steps > BUDGET) {
                return -1;
            }
            const struct inst *in = &prog[pc];
            if (in->op == O_CHAR || in->op == O_ANY || in->op == O_ANYNL ||
                in->op == O_SET) {
                uint32_t ch;
                if (pos >= c->n) {
                    break;
                }
                size_t k = __re_char(c->s, pos, c->n, &ch);
                if (!takes(c, in, ch)) {
                    break;
                }
                pos += k;
                pc++;
                continue;
            }

            if (in->op == O_JMP) {
                pc = in->x;
                continue;
            }
            if (in->op == O_SPLIT) {
                if (push(b, (struct frame){in->y, (long)pos, 0})) {
                    return -1;
                }
                pc = in->x;
                continue;
            }
            if (in->op == O_LOOP) {
                long *last = &b->caps[b->nslots + pc];
                if (*last == (long)pos) {
                    pc = in->y;
                    continue;
                }
                if (push(b, (struct frame){-1, *last, b->nslots + pc}) ||
                    push(b, (struct frame){in->y, (long)pos, 0})) {
                    return -1;
                }
                *last = (long)pos;
                pc = in->x;
                continue;
            }
            if (in->op == O_LOOPMIN) {
                if (b->caps[b->nslots + pc] != (long)pos &&
                    push(b, (struct frame){-2 - pc, (long)pos, 0})) {
                    return -1;
                }
                pc = in->y;
                continue;
            }
            if (in->op == O_NONEMPTY) {
                if (b->caps[in->x] == (long)pos) {
                    break;
                }
                pc++;
                continue;
            }
            if (in->op == O_SAVE || in->op == O_MARK) {
                if (in->x < b->nslots) {
                    if (push(b, (struct frame){-1, b->caps[in->x], in->x})) {
                        return -1;
                    }
                    b->caps[in->x] = (long)pos;
                }
                pc++;
                continue;
            }
            if (in->op == O_BOL || in->op == O_EOL || in->op == O_WORD) {
                if (!holds(c, in, pos)) {
                    break;
                }
                pc++;
                continue;
            }
            if (in->op == O_BREF) {
                long k = bref(c, b->caps, in->x, pos);
                if (k < 0) {
                    break;
                }
                pos += (size_t)k;
                pc++;
                continue;
            }
            // O_MATCH
            if (target == -2) {
                *best = (long)pos;
                return 1;
            }
            if (target < 0) {
                if ((long)pos > *best) {
                    *best = (long)pos;
                }
                break;
            }
            if ((long)pos == target) {
                return 1;
            }
            break;
        }
    }
    return target < 0 ? *best >= 0 : 0;
}

int regexec(const regex_t *__restrict re, const char *__restrict s,
            size_t nmatch, regmatch_t *__restrict pm, int eflags) {
    const struct re *r = re->__re;
    size_t base = 0;
    size_t len;
    if (eflags & REG_STARTEND) {
        base = (size_t)pm[0].rm_so;
        len = (size_t)(pm[0].rm_eo - pm[0].rm_so);
    } else {
        len = strlen(s);
    }
    struct ctx c = {r, s + base, len, eflags, !!(r->flags & REG_ICASE)};
    int want = !(r->flags & REG_NOSUB) && nmatch > 0;
    int nslots = 2 * (r->nsub + 1) + r->nmarks;
    long *caps = malloc((size_t)(nslots + r->n) * sizeof(long));
    if (!caps) {
        return REG_ESPACE;
    }
    for (int i = 0; i < nslots + r->n; i++) {
        caps[i] = -1;
    }

    size_t so = 0, eo = 0;
    int found;
    if (!r->has_bref) {
        found = longest(&c, &so, &eo);
        if (found > 0 && (want || r->has_min) &&
            place_groups(&c, so, &eo, r->has_min, caps, nslots) <= 0) {
            found = -1;
        }
    } else {
        struct bt b = {.c = &c, .caps = caps, .nslots = nslots};
        long best;
        found = 0;
        for (size_t start = 0; start <= c.n && !found;) {
            found = backtrack(&b, start, r->has_min ? -2 : -1, &best);
            if (found > 0) {
                so = start;
                eo = (size_t)best;
                break;
            }
            if (found < 0 || start == c.n) {
                break;
            }
            uint32_t ch;
            start += __re_char(c.s, start, c.n, &ch);
        }
        if (found > 0 && want && !r->has_min) {
            for (int i = 0; i < nslots + r->n; i++) {
                caps[i] = -1;
            }
            found = backtrack(&b, so, (long)eo, &best);
            if (!found) {
                found = -1;
            }
        }
        free(b.st);
    }
    if (found <= 0) {
        free(caps);
        return found < 0 ? REG_ESPACE : REG_NOMATCH;
    }
    if (want) {
        caps[0] = (long)so;
        caps[1] = (long)eo;
        for (size_t i = 0; i < nmatch; i++) {
            int in = i <= (size_t)r->nsub;
            pm[i].rm_so = in ? caps[2 * i] : -1;
            pm[i].rm_eo = in ? caps[2 * i + 1] : -1;
            if (pm[i].rm_so < 0 || pm[i].rm_eo < 0) {
                pm[i].rm_so = pm[i].rm_eo = -1;
            } else {
                pm[i].rm_so += (regoff_t)base;
                pm[i].rm_eo += (regoff_t)base;
            }
        }
    }
    free(caps);
    return 0;
}
