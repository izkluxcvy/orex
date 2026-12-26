#include <ctype.h>
#include <err.h>
#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char **args;
static int nargs, pos;

struct val {
    char *s;
    long long n;
    int num; // 1: n holds it, -1: an integer too big for it
};

[[noreturn]] static void syntax(void) { errx(2, "syntax error"); }

static int is_int(const char *s, long long *out) {
    // Check for digits, perhaps after a -
    const char *p = s;
    if (*p == '-') {
        p++;
    }
    if (!*p) {
        return 0;
    }
    for (const char *q = p; *q; q++) {
        if (!isdigit((unsigned char)*q)) {
            return 0;
        }
    }

    // Check it is in range
    char *e;
    errno = 0;
    long long v = strtoll(s, &e, 10);
    if (*e) {
        return 0;
    }
    *out = v;
    return errno == ERANGE ? -1 : 1;
}

static struct val str(char *s) {
    struct val v = {s, 0, 0};
    v.num = is_int(s, &v.n);
    return v;
}

static struct val num(long long n) {
    char *s = malloc(24);
    if (!s) {
        err(2, NULL);
    }
    snprintf(s, 24, "%lld", n);
    return (struct val){s, n, 1};
}

static int is_null(struct val v) { return !*v.s || (v.num && v.n == 0); }

static const char *peek(void) { return pos < nargs ? args[pos] : NULL; }

static int is(const char *op) { return peek() && !strcmp(peek(), op); }

static struct val or_expr(void);

static struct val primary(void) {
    if (pos >= nargs) {
        syntax();
    }
    if (is("(")) {
        pos++;
        struct val v = or_expr();
        if (!is(")")) {
            syntax();
        }
        pos++;
        return v;
    }
    return str(args[pos++]);
}

static struct val match_expr(void) {
    struct val a = primary();
    while (is(":")) {
        pos++;

        // Compile the right side
        struct val b = primary();
        regex_t re;
        regmatch_t m[2];
        if (regcomp(&re, b.s, 0)) {
            errx(2, "%s: bad expression", b.s);
        }

        // Match, only at the start
        int hit = !regexec(&re, a.s, 2, m, 0) && m[0].rm_so == 0;

        // A group: give what it matched; otherwise how many characters
        if (re.re_nsub > 0) {
            a = str(hit && m[1].rm_so >= 0
                        ? strndup(a.s + m[1].rm_so, m[1].rm_eo - m[1].rm_so)
                        : "");
        } else {
            long long chars = 0;
            if (hit) {
                for (regoff_t i = 0; i < m[0].rm_eo;) {
                    int k = mblen(a.s + i, m[0].rm_eo - i);
                    i += k > 0 ? k : 1, chars++;
                }
            }
            a = num(chars);
        }
        regfree(&re);
    }
    return a;
}

static int both_int(struct val a, struct val b) {
    if (!a.num || !b.num) {
        return 0;
    }
    if (a.num < 0 || b.num < 0) {
        errx(2, "%s: out of range", a.num < 0 ? a.s : b.s);
    }
    return 1;
}

static long long arith(struct val a, struct val b, char op) {
    if (!both_int(a, b)) {
        errx(2, "non-integer argument");
    }
    long long r = 0;
    switch (op) {
    case '+':
        if (__builtin_add_overflow(a.n, b.n, &r)) {
            errx(2, "overflow");
        }
        break;
    case '-':
        if (__builtin_sub_overflow(a.n, b.n, &r)) {
            errx(2, "overflow");
        }
        break;
    case '*':
        if (__builtin_mul_overflow(a.n, b.n, &r)) {
            errx(2, "overflow");
        }
        break;
    default:
        if (!b.n) {
            errx(2, "division by zero");
        }
        if (a.n == LLONG_MIN && b.n == -1) {
            errx(2, "overflow");
        }
        r = op == '/' ? a.n / b.n : a.n % b.n;
    }
    return r;
}

static struct val mul_expr(void) {
    struct val a = match_expr();
    while (is("*") || is("/") || is("%")) {
        char op = args[pos++][0];
        a = num(arith(a, match_expr(), op));
    }
    return a;
}

static struct val add_expr(void) {
    struct val a = mul_expr();
    while (is("+") || is("-")) {
        char op = args[pos++][0];
        a = num(arith(a, mul_expr(), op));
    }
    return a;
}

static struct val cmp_expr(void) {
    struct val a = add_expr();
    static const char *ops[] = {"=", "!=", "<", "<=", ">", ">="};
    for (;;) {
        int k = -1;
        for (int i = 0; i < 6; i++) {
            if (is(ops[i])) {
                k = i;
            }
        }
        if (k < 0) {
            return a;
        }
        pos++;
        struct val b = add_expr();
        int c = both_int(a, b) ? (a.n > b.n) - (a.n < b.n) : strcoll(a.s, b.s);
        int r = k == 0   ? c == 0
                : k == 1 ? c != 0
                : k == 2 ? c < 0
                : k == 3 ? c <= 0
                : k == 4 ? c > 0
                         : c >= 0;
        a = num(r);
    }
}

static struct val and_expr(void) {
    struct val a = cmp_expr();
    while (is("&")) {
        pos++;
        struct val b = cmp_expr();
        if (is_null(a) || is_null(b)) {
            a = num(0);
        }
    }
    return a;
}

static struct val or_expr(void) {
    struct val a = and_expr();
    while (is("|")) {
        pos++;
        struct val b = and_expr();
        if (is_null(a)) {
            a = is_null(b) ? num(0) : b;
        }
    }
    return a;
}

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");
    args = argv + 1, nargs = argc - 1;
    if (nargs && !strcmp(args[0], "--")) {
        args++, nargs--;
    }
    if (!nargs) {
        syntax();
    }
    struct val v = or_expr();
    if (pos != nargs) {
        syntax();
    }
    puts(v.s);
    if (fflush(stdout)) {
        err(2, "stdout");
    }
    return is_null(v) ? 1 : 0;
}
