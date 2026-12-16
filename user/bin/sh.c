#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <limits.h>
#include <pwd.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "shedit.h"

extern char **environ;

/*
 * memory
 */

struct chunk {
    struct chunk *next;
    size_t used, size;
    char data[];
};

struct arena {
    struct chunk *chunks;
    int keep;
};

static struct arena *arena;

static void *xmalloc(size_t n) {
    void *p = malloc(n ? n : 1);
    if (!p) {
        fputs("sh: out of memory\n", stderr);
        _exit(2);
    }
    return p;
}

static void *xrealloc(void *p, size_t n) {
    p = realloc(p, n ? n : 1);
    if (!p) {
        fputs("sh: out of memory\n", stderr);
        _exit(2);
    }
    return p;
}

static char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    return memcpy(xmalloc(n), s, n);
}

static void *anew(size_t n) {
    n = (n + 15) & ~(size_t)15;
    struct chunk *c = arena->chunks;
    if (!c || c->size - c->used < n) {
        size_t size = n > 4000 ? n : 4000;
        c = xmalloc(sizeof(*c) + size);
        c->size = size;
        c->used = 0;
        c->next = arena->chunks;
        arena->chunks = c;
    }
    void *p = c->data + c->used;
    c->used += n;
    memset(p, 0, n);
    return p;
}

static char *astrndup(const char *s, size_t n) {
    char *p = anew(n + 1);
    memcpy(p, s, n);
    return p;
}

static struct arena *arena_new() {
    struct arena *a = xmalloc(sizeof(*a));
    a->chunks = nullptr;
    a->keep = 0;
    return a;
}

static void arena_free(struct arena *a) {
    while (a->chunks) {
        struct chunk *c = a->chunks;
        a->chunks = c->next;
        free(c);
    }
    free(a);
}

struct str {
    char *s;
    size_t n, cap;
};

static void sadd(struct str *b, const char *s, size_t n) {
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->s = xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = '\0';
}

static void sputc(struct str *b, char c) { sadd(b, &c, 1); }
static void sputs(struct str *b, const char *s) { sadd(b, s, strlen(s)); }

/*
 * shell state
 */

static int interactive, job_control, in_child;
static int last_status, exiting;
static int substs;
static pid_t shell_pid;
static long last_bg;
static int opt_e, opt_x, opt_u, opt_f, opt_a, opt_n, opt_v, opt_C, opt_b, opt_h,
    opt_m;
static int opt_ignoreeof, opt_nolog, opt_pipefail, opt_vi;
static int in_condition;
static int loop_depth, breaking, continuing, returning, func_depth;
static char *arg0 = "sh";
static char **params;
static int nparams;
static jmp_buf *on_error;
static int fail_code = 2;
static int fail_fatal = 1;

static void run_traps();
[[noreturn]] static void sh_exit(int status);

[[noreturn]] static void fail_quietly(int code) {
    last_status = code;
    if (!interactive && !in_child && fail_fatal) {
        sh_exit(last_status);
    }
    if (on_error) {
        longjmp(*on_error, 1);
    }
    sh_exit(last_status);
}

[[noreturn]] static void fail(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    fputs("sh: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    last_status = fail_code;
    if (!interactive && !in_child && fail_fatal) {
        sh_exit(last_status);
    }
    if (on_error) {
        longjmp(*on_error, 1);
    }
    sh_exit(last_status);
}

/*
 * variables
 */

#define V_EXPORT   1
#define V_READONLY 2

struct var {
    char *name, *value;
    int flags;
    struct var *next;
};

static struct var *vars;

static struct var *var_find(const char *name, size_t len) {
    for (struct var *v = vars; v; v = v->next) {
        if (strlen(v->name) == len && !memcmp(v->name, name, len)) {
            return v;
        }
    }
    return nullptr;
}

static const char *var_get(const char *name) {
    struct var *v = var_find(name, strlen(name));
    return v ? v->value : nullptr;
}

static bool is_name_n(const char *s, size_t n) {
    if (!n || (!isalpha((unsigned char)s[0]) && s[0] != '_')) {
        return false;
    }
    for (size_t i = 1; i < n; i++) {
        if (!isalnum((unsigned char)s[i]) && s[i] != '_') {
            return false;
        }
    }
    return true;
}

static int is_name(const char *s) { return is_name_n(s, strlen(s)); }

static int var_set(const char *name, const char *value, int flags) {
    struct var *v = var_find(name, strlen(name));
    if (v && (v->flags & V_READONLY)) {
        fprintf(stderr, "sh: %s: readonly variable\n", name);
        return 1;
    }
    if (!v) {
        v = xmalloc(sizeof(*v));
        v->name = xstrdup(name);
        v->value = nullptr;
        v->flags = 0;
        v->next = vars;
        vars = v;
    }
    if (value) {
        char *old = v->value;
        v->value = xstrdup(value);
        free(old);
    }
    v->flags |= flags | (opt_a ? V_EXPORT : 0);
    return 0;
}

static int var_unset(const char *name) {
    for (struct var **pp = &vars; *pp; pp = &(*pp)->next) {
        struct var *v = *pp;
        if (!strcmp(v->name, name)) {
            if (v->flags & V_READONLY) {
                fprintf(stderr, "sh: %s: readonly variable\n", name);
                return 1;
            }
            *pp = v->next;
            free(v->name);
            free(v->value);
            free(v);
            return 0;
        }
    }
    return 0;
}

static char **make_env(char **extra, int nextra) {
    int n = nextra;
    for (struct var *v = vars; v; v = v->next) {
        n += (v->flags & V_EXPORT) && v->value;
    }
    char **env = xmalloc((size_t)(n + 1) * sizeof(*env));
    int k = 0;
    for (int i = 0; i < nextra; i++) {
        env[k++] = extra[i];
    }
    for (struct var *v = vars; v; v = v->next) {
        if (!(v->flags & V_EXPORT) || !v->value) {
            continue;
        }
        size_t nl = strlen(v->name);
        int dup = 0;
        for (int i = 0; i < nextra; i++) {
            dup |= !strncmp(extra[i], v->name, nl) && extra[i][nl] == '=';
        }
        if (dup) {
            continue;
        }
        char *e = xmalloc(nl + strlen(v->value) + 2);
        sprintf(e, "%s=%s", v->name, v->value);
        env[k++] = e;
    }
    env[k] = nullptr;
    return env;
}

/*
 * functions
 */

struct node;

struct func {
    char *name;
    struct node *body;
    struct arena *arena;
    struct func *next;
};

static struct func *funcs;

static struct func *func_find(const char *name) {
    for (struct func *f = funcs; f; f = f->next) {
        if (!strcmp(f->name, name)) {
            return f;
        }
    }
    return nullptr;
}

/*
 * history
 */

static struct str hist_pending;
static int hist_on;

static volatile int got_sigint;

/*
 * input
 */

struct src {
    const char *str;
    size_t pos;
    int fd;
    char buf[4096];
    size_t bpos, blen;
    int prompt;
    int line_start;
    int eof;
    char *eline;
    size_t epos;
};

#define PS1 1
#define PS2 2

static void print_prompt(int which);
[[noreturn]] static void fail_quietly(int code);

static char *prompt_text(int which);

static int edit_line(struct src *s) {
    char *ps = prompt_text(s->prompt);
    s->prompt = PS2;
    int intr;
    char *line = vi_edit(ps ? ps : "", &intr);
    free(ps);
    if (intr) {
        got_sigint = 0;
        s->line_start = 1;
        fail_quietly(130);
    }
    if (!line) {
        s->eof = 1;
        return EOF;
    }
    s->eline = line;
    s->epos = 0;
    return 0;
}

static int src_getc(struct src *s) {

    if (s->str) {
        return s->str[s->pos] ? (unsigned char)s->str[s->pos++] : EOF;
    }

    if (!s->eline && s->bpos == s->blen && !s->eof && s->prompt &&
        s->line_start && s->fd == 0 && opt_vi && isatty(STDIN_FILENO) &&
        isatty(STDERR_FILENO) && edit_line(s) == EOF) {
        return EOF;
    }
    if (s->eline) {
        int c = (unsigned char)s->eline[s->epos++];
        if (!s->eline[s->epos]) {
            free(s->eline);
            s->eline = nullptr;
        }
        s->line_start = c == '\n';
        if (s->prompt && hist_on) {
            sputc(&hist_pending, (char)c);
        }
        return c;
    }
    if (s->bpos == s->blen) {
        if (s->eof) {
            return EOF;
        }
        if (s->prompt && s->line_start) {
            print_prompt(s->prompt);
            s->prompt = PS2;
        }
        size_t want = s->fd == 0 ? 1 : sizeof(s->buf);
        ssize_t n;
        do {
            n = read(s->fd, s->buf, want);
            if (n < 0 && errno == EINTR) {
                if (got_sigint && s->prompt) {
                    got_sigint = 0;
                    s->line_start = 1;
                    fputc('\n', stderr);
                    fail_quietly(130);
                }
                run_traps();
            }
        } while (n < 0 && errno == EINTR);
        if (n <= 0) {
            s->eof = 1;
            return EOF;
        }
        s->bpos = 0;
        s->blen = (size_t)n;
    }
    int c = (unsigned char)s->buf[s->bpos++];
    s->line_start = c == '\n';
    if (s->prompt && hist_on) {
        sputc(&hist_pending, (char)c);
    }
    return c;
}

/*
 * lexing
 */

enum tok {
    T_WORD,
    T_NEWLINE,
    T_EOF,
    T_SEMI,
    T_AMP,
    T_PIPE,
    T_AND,
    T_OR,
    T_DSEMI,
    T_LPAREN,
    T_RPAREN,
    T_REDIR,
};

enum { R_IN, R_OUT, R_APPEND, R_DUPIN, R_DUPOUT, R_RDWR, R_HERE, R_CLOBBER };

struct redir {
    int fd, op;
    char *word;
    char *here;
    int here_raw;
    int strip;
    struct redir *next;
};

struct token {
    enum tok t;
    char *text;
    int op, io;
    int strip;
};

struct alias {
    char *name, *value;
    int busy;
    struct alias *next;
};
static struct alias *aliases;

struct alias_src {
    char *text;
    size_t pos;
    struct alias *a;
};

struct parser {
    struct src *src;
    struct alias_src astack[16];
    int nastack;
    int alias_next;
    int pushed[16];
    int npushed;
    struct token la[4];
    int nla;
    struct redir *pending[16];
    int npending;
    int error;
    int depth;
};

static int input_getc(struct parser *p) {
    while (p->nastack) {
        struct alias_src *a = &p->astack[p->nastack - 1];
        if (a->text[a->pos]) {
            return (unsigned char)a->text[a->pos++];
        }
        if (a->a) {
            size_t n = strlen(a->a->value);
            a->a->busy = 2;
            if (n &&
                (a->a->value[n - 1] == ' ' || a->a->value[n - 1] == '\t')) {
                p->alias_next = 1;
            }
        }
        free(a->text);
        p->nastack--;
    }
    return src_getc(p->src);
}

static int pgetc(struct parser *p) {
    if (p->npushed) {
        return p->pushed[--p->npushed];
    }
    while (1) {
        int c = input_getc(p);
        if (c != '\\') {
            return c;
        }
        int d = input_getc(p);
        if (d == '\n') {
            continue;
        }
        if (d != EOF) {
            p->pushed[p->npushed++] = d;
        }
        return c;
    }
}

static int pgetc_raw(struct parser *p) {
    return p->npushed ? p->pushed[--p->npushed] : input_getc(p);
}

static void pungetc(struct parser *p, int c) {
    if (c != EOF) {
        p->pushed[p->npushed++] = c;
    }
}

[[noreturn]] static void syntax(struct parser *p, const char *what);

static void lex_nested(struct parser *p, struct str *b, int close) {
    int depth = 1;
    for (;;) {
        int c = pgetc_raw(p);
        if (c == EOF) {
            syntax(p, "unexpected end of input");
        }
        sputc(b, (char)c);
        if (c == '\\' && close != '`') {
            int d = pgetc_raw(p);
            if (d != EOF) {
                sputc(b, (char)d);
            }
            continue;
        }
        if (c == '\\') {
            int d = pgetc_raw(p);
            if (d != EOF) {
                sputc(b, (char)d);
            }
            continue;
        }
        if (close == '`') {
            if (c == '`') {
                return;
            }
            continue;
        }
        if (c == '\'') {
            while ((c = pgetc_raw(p)) != EOF && c != '\'') {
                sputc(b, (char)c);
            }
            if (c == EOF) {
                syntax(p, "unterminated quote");
            }
            sputc(b, '\'');
        } else if (c == '"') {
            while ((c = pgetc_raw(p)) != EOF && c != '"') {
                sputc(b, (char)c);
                if (c == '\\') {
                    int d = pgetc_raw(p);
                    if (d != EOF) {
                        sputc(b, (char)d);
                    }
                }
            }
            if (c == EOF) {
                syntax(p, "unterminated quote");
            }
            sputc(b, '"');
        } else if (c == '`') {
            lex_nested(p, b, '`');
        } else if (c == '$') {
            int d = pgetc_raw(p);
            if (d == '(' || d == '{') {
                sputc(b, (char)c);
                lex_nested(p, b, d == '(' ? ')' : '}');
            } else {
                pungetc(p, d);
            }
        } else if (c == (close == ')' ? '(' : '{')) {
            depth++;
        } else if (c == close && --depth == 0) {
            return;
        }
    }
}

static int is_meta(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '&' ||
           c == '|' || c == '<' || c == '>' || c == '(' || c == ')' || c == EOF;
}

static void read_heredocs(struct parser *p);

static struct token lex(struct parser *p) {
    for (struct alias *a = aliases; a; a = a->next) {
        if (a->busy == 2) {
            a->busy = 0;
        }
    }
    int c;
    for (;;) {
        c = pgetc(p);
        if (c == ' ' || c == '\t') {
            continue;
        }
        if (c == '#') {
            while ((c = pgetc(p)) != EOF && c != '\n') {
            }
        }
        break;
    }

    struct token t = {.io = -1};

    switch (c) {
    case EOF:
        t.t = T_EOF;
        return t;
    case '\n':
        if (p->npending) {
            read_heredocs(p);
        }
        t.t = T_NEWLINE;
        return t;
    case ';':
        if ((c = pgetc(p)) == ';') {
            t.t = T_DSEMI;
            return t;
        }
        pungetc(p, c);
        t.t = T_SEMI;
        return t;
    case '&':
        if ((c = pgetc(p)) == '&') {
            t.t = T_AND;
            return t;
        }
        pungetc(p, c);
        t.t = T_AMP;
        return t;
    case '|':
        if ((c = pgetc(p)) == '|') {
            t.t = T_OR;
            return t;
        }
        pungetc(p, c);
        t.t = T_PIPE;
        return t;
    case '(':
        t.t = T_LPAREN;
        return t;
    case ')':
        t.t = T_RPAREN;
        return t;
    }

    struct str b = {0};
    sadd(&b, "", 0);
    for (int first = 1;; first = 0) {
        if (first && (c == '<' || c == '>')) {
            break;
        }
        if (is_meta(c)) {
            break;
        }
        sputc(&b, (char)c);
        if (c == '\\') {
            int d = pgetc_raw(p);
            if (d != EOF) {
                sputc(&b, (char)d);
            }
        } else if (c == '\'') {
            while ((c = pgetc_raw(p)) != EOF && c != '\'') {
                sputc(&b, (char)c);
            }
            if (c == EOF) {
                syntax(p, "unterminated quote");
            }
            sputc(&b, '\'');
        } else if (c == '"') {
            while ((c = pgetc(p)) != EOF && c != '"') {
                sputc(&b, (char)c);
                if (c == '\\') {
                    int d = pgetc_raw(p);
                    if (d != EOF) {
                        sputc(&b, (char)d);
                    }
                } else if (c == '`') {
                    lex_nested(p, &b, '`');
                } else if (c == '$') {
                    int d = pgetc_raw(p);
                    if (d == '(' || d == '{') {
                        sputc(&b, (char)d);
                        lex_nested(p, &b, d == '(' ? ')' : '}');
                    } else {
                        pungetc(p, d);
                    }
                }
            }
            if (c == EOF) {
                syntax(p, "unterminated quote");
            }
            sputc(&b, '"');
        } else if (c == '`') {
            lex_nested(p, &b, '`');
        } else if (c == '$') {
            int d = pgetc_raw(p);
            if (d == '(' || d == '{') {
                sputc(&b, (char)c);
                lex_nested(p, &b, d == '(' ? ')' : '}');
            } else {
                pungetc(p, d);
            }
        }
        c = pgetc(p);
    }

    bool all_digits = b.n > 0;
    for (size_t i = 0; i < b.n; i++) {
        all_digits &= isdigit((unsigned char)b.s[i]) != 0;
    }
    if (c == '<' || c == '>') {
        if (b.n && !all_digits) {
            pungetc(p, c);
            t.t = T_WORD;
            t.text = astrndup(b.s, b.n);
            free(b.s);
            return t;
        }
        t.io = b.n ? atoi(b.s) : -1;
        free(b.s);
        int d = pgetc(p);
        t.t = T_REDIR;
        if (c == '<') {
            if (d == '<') {
                int e = pgetc(p);
                t.op = R_HERE;
                t.strip = e == '-';
                if (!t.strip) {
                    pungetc(p, e);
                }
            } else if (d == '&') {
                t.op = R_DUPIN;
            } else if (d == '>') {
                t.op = R_RDWR;
            } else {
                pungetc(p, d);
                t.op = R_IN;
            }
        } else {
            t.op = d == '>'   ? R_APPEND
                   : d == '&' ? R_DUPOUT
                   : d == '|' ? R_CLOBBER
                              : R_OUT;
            if (t.op == R_OUT) {
                pungetc(p, d);
            }
        }
        return t;
    }
    pungetc(p, c);
    t.t = T_WORD;
    t.text = astrndup(b.s, b.n);
    free(b.s);
    return t;
}

static struct token *peek(struct parser *p) {
    if (!p->nla) {
        p->la[p->nla++] = lex(p);
    }
    return &p->la[p->nla - 1];
}

static struct token take(struct parser *p) {
    peek(p);
    return p->la[--p->nla];
}

static void untake(struct parser *p, struct token t) { p->la[p->nla++] = t; }

static struct alias *alias_find(const char *name) {
    for (struct alias *a = aliases; a; a = a->next) {
        if (!strcmp(a->name, name)) {
            return a;
        }
    }
    return nullptr;
}

const char *sh_alias_value(const char *name) {
    struct alias *a = alias_find(name);
    return a ? a->value : nullptr;
}

static int try_alias(struct parser *p) {
    struct token *t = peek(p);
    if (t->t != T_WORD || p->nla != 1 || strpbrk(t->text, "\\'\"$`") ||
        p->nastack == 16) {
        return 0;
    }
    struct alias *a = alias_find(t->text);
    if (!a || a->busy) {
        return 0;
    }
    take(p);
    if (p->npushed) {
        char *tail = xmalloc((size_t)p->npushed + 1);
        for (int i = 0; i < p->npushed; i++) {
            tail[i] = (char)p->pushed[p->npushed - 1 - i];
        }
        tail[p->npushed] = '\0';
        p->npushed = 0;
        p->astack[p->nastack++] = (struct alias_src){tail, 0, nullptr};
        if (p->nastack == 16) {
            return 0;
        }
    }
    a->busy = 1;
    p->astack[p->nastack++] = (struct alias_src){xstrdup(a->value), 0, a};
    return 1;
}

static void syntax(struct parser *p, const char *what) {
    p->error = 1;
    fprintf(stderr, "sh: syntax error: %s\n", what);
    last_status = 2;
    if (on_error) {
        longjmp(*on_error, 1);
    }
    sh_exit(2);
}

static void read_heredocs(struct parser *p) {
    int n = p->npending;
    p->npending = 0;
    for (int i = 0; i < n; i++) {
        struct redir *r = p->pending[i];
        struct str delim = {0};
        sadd(&delim, "", 0);
        for (const char *s = r->word; *s; s++) {
            if (*s == '\\' && s[1]) {
                sputc(&delim, *++s);
                r->here_raw = 1;
            } else if (*s == '\'' || *s == '"') {
                r->here_raw = 1;
            } else {
                sputc(&delim, *s);
            }
        }
        struct str body = {0};
        sadd(&body, "", 0);
        for (;;) {
            struct str line = {0};
            sadd(&line, "", 0);
            int c;
            while ((c = pgetc_raw(p)) != EOF && c != '\n') {
                sputc(&line, (char)c);
            }
            const char *l = line.s;
            if (r->strip) {
                while (*l == '\t') {
                    l++;
                }
            }
            if (!strcmp(l, delim.s) || (c == EOF && !*l)) {
                free(line.s);
                break;
            }
            sputs(&body, l);
            sputc(&body, '\n');
            free(line.s);
            if (c == EOF) {
                break;
            }
        }
        r->here = astrndup(body.s, body.n);
        free(body.s);
        free(delim.s);
    }
}

/*
 * parsing
 */

enum ntype {
    N_SIMPLE,
    N_PIPE,
    N_AND,
    N_OR,
    N_SEQ,
    N_BG,
    N_SUBSHELL,
    N_GROUP,
    N_IF,
    N_WHILE,
    N_UNTIL,
    N_FOR,
    N_CASE,
    N_FUNC,
};

struct case_item {
    char **pats;
    int npats;
    struct node *body;
    struct case_item *next;
};

struct node {
    enum ntype type;
    struct node *a, *b, *c;
    char **words;
    int nwords;
    bool has_in;
    char **assigns;
    int nassigns;
    struct node **cmds;
    int ncmds, bang;
    char *name;
    struct case_item *items;
    struct redir *redirs;
    char *text;
    int line;
};

static struct node *nnew(enum ntype t) {
    struct node *n = anew(sizeof(*n));
    n->type = t;
    return n;
}

static bool is_word(struct token *t, const char *w) {
    return t->t == T_WORD && !strcmp(t->text, w);
}

static bool reserved(const char *w) {
    static const char *const list[] = {
        "if",   "then",  "else",  "elif", "fi", "do", "done", "case",
        "esac", "while", "until", "for",  "{",  "}",  "!",    "in"};
    for (size_t i = 0; i < sizeof(list) / sizeof(list[0]); i++) {
        if (!strcmp(w, list[i])) {
            return true;
        }
    }
    return false;
}

static void linebreak(struct parser *p) {
    while (peek(p)->t == T_NEWLINE) {
        take(p);
    }
}

static void expect_word(struct parser *p, const char *w) {
    linebreak(p);
    if (!is_word(peek(p), w)) {
        char msg[64];
        snprintf(msg, sizeof(msg), "expected \"%s\"", w);
        syntax(p, msg);
    }
    take(p);
}

static struct node *parse_list(struct parser *p, int top);
static struct node *parse_command(struct parser *p);

static bool ends_list(struct token *t) {
    static const char *const stops[] = {"then", "else", "elif", "fi",
                                        "do",   "done", "esac", "}"};
    if (t->t == T_RPAREN || t->t == T_DSEMI || t->t == T_EOF) {
        return true;
    }
    for (size_t i = 0; t->t == T_WORD && i < sizeof(stops) / sizeof(stops[0]);
         i++) {
        if (!strcmp(t->text, stops[i])) {
            return true;
        }
    }
    return false;
}

static struct node *compound_list(struct parser *p) {
    p->depth++;
    linebreak(p);
    struct node *n = parse_list(p, 0);
    if (!n) {
        syntax(p, "empty command list");
    }
    p->depth--;
    return n;
}

static bool parse_redir(struct parser *p, struct redir **list) {
    if (peek(p)->t != T_REDIR) {
        return false;
    }
    struct token t = take(p);
    struct token w = take(p);
    if (w.t != T_WORD) {
        syntax(p, "expected word after redirection");
    }
    struct redir *r = anew(sizeof(*r));
    r->op = t.op;
    r->fd =
        t.io >= 0 ? t.io
        : (t.op == R_IN || t.op == R_DUPIN || t.op == R_RDWR || t.op == R_HERE)
            ? 0
            : 1;
    r->word = w.text;
    r->strip = t.strip;
    if (t.op == R_HERE) {
        if (p->npending == 16) {
            syntax(p, "too many heredocuments");
        }
        p->pending[p->npending++] = r;
    }
    struct redir **tail = list;
    while (*tail) {
        tail = &(*tail)->next;
    }
    *tail = r;
    return true;
}

static void redirect_list(struct parser *p, struct node *n) {
    while (parse_redir(p, &n->redirs)) {
    }
}

static struct node *parse_if(struct parser *p) {
    struct node *n = nnew(N_IF);
    n->a = compound_list(p);
    expect_word(p, "then");
    n->b = compound_list(p);
    linebreak(p);
    if (is_word(peek(p), "elif")) {
        take(p);
        n->c = parse_if(p);
        return n;
    }
    if (is_word(peek(p), "else")) {
        take(p);
        n->c = compound_list(p);
    }
    expect_word(p, "fi");
    return n;
}

static struct node *do_group(struct parser *p) {
    expect_word(p, "do");
    struct node *n = compound_list(p);
    expect_word(p, "done");
    return n;
}

static struct node *parse_for(struct parser *p) {
    struct node *n = nnew(N_FOR);
    struct token v = take(p);
    if (v.t != T_WORD || !is_name(v.text)) {
        syntax(p, "expected name after for");
    }
    n->name = v.text;
    linebreak(p);
    if (is_word(peek(p), "in")) {
        take(p);
        n->has_in = true;
        char **w = nullptr;
        int nw = 0;
        while (peek(p)->t == T_WORD) {
            w = xrealloc(w, (size_t)(nw + 1) * sizeof(*w));
            w[nw++] = take(p).text;
        }
        n->words = anew((size_t)(nw + 1) * sizeof(*w));
        memcpy(n->words, w, (size_t)nw * sizeof(*w));
        n->nwords = nw;
        free(w);
        if (peek(p)->t != T_SEMI && peek(p)->t != T_NEWLINE) {
            syntax(p, "expected ; or newline after for list");
        }
        take(p);
    } else if (peek(p)->t == T_SEMI) {
        take(p);
    }
    n->a = do_group(p);
    return n;
}

static struct node *parse_case(struct parser *p) {
    struct node *n = nnew(N_CASE);
    struct token w = take(p);
    if (w.t != T_WORD) {
        syntax(p, "expected word after case");
    }
    n->name = w.text;
    expect_word(p, "in");
    struct case_item **tail = &n->items;
    p->depth++;
    for (;;) {
        linebreak(p);
        if (is_word(peek(p), "esac")) {
            take(p);
            break;
        }
        struct case_item *item = anew(sizeof(*item));
        if (peek(p)->t == T_LPAREN) {
            take(p);
        }
        char **pats = nullptr;
        int npats = 0;
        for (;;) {
            struct token t = take(p);
            if (t.t != T_WORD) {
                syntax(p, "expected word in case pattern");
            }
            pats = xrealloc(pats, (size_t)(npats + 1) * sizeof(*pats));
            pats[npats++] = t.text;
            if (peek(p)->t == T_PIPE) {
                take(p);
                continue;
            }
            if (take(p).t != T_RPAREN) {
                syntax(p, "expected ) after case pattern");
            }
            break;
        }
        item->pats = anew((size_t)npats * sizeof(*pats));
        memcpy(item->pats, pats, (size_t)npats * sizeof(*pats));
        item->npats = npats;
        free(pats);
        linebreak(p);
        if (peek(p)->t != T_DSEMI && !is_word(peek(p), "esac")) {
            item->body = parse_list(p, 0);
        }
        *tail = item;
        tail = &item->next;
        linebreak(p);
        if (peek(p)->t == T_DSEMI) {
            take(p);
            continue;
        }
        expect_word(p, "esac");
        break;
    }
    p->depth--;
    return n;
}

static struct node *parse_simple(struct parser *p) {
    struct node *n = nnew(N_SIMPLE);
    char **w = nullptr;
    char **as = nullptr;
    int nw = 0, na = 0;
    for (;;) {
        if (parse_redir(p, &n->redirs)) {
            continue;
        }
        if (p->alias_next && nw) {
            p->alias_next = 0;
            while (try_alias(p)) {
            }
        }
        struct token *t = peek(p);
        if (t->t != T_WORD) {
            break;
        }
        char *eq = strchr(t->text, '=');
        if (!nw && eq && eq != t->text &&
            is_name_n(t->text, (size_t)(eq - t->text))) {
            as = xrealloc(as, (size_t)(na + 1) * sizeof(*as));
            as[na++] = take(p).text;
            continue;
        }
        w = xrealloc(w, (size_t)(nw + 1) * sizeof(*w));
        w[nw++] = take(p).text;
    }
    n->words = anew((size_t)(nw + 1) * sizeof(*w));
    memcpy(n->words, w, (size_t)nw * sizeof(*w));
    n->nwords = nw;
    n->assigns = anew((size_t)(na + 1) * sizeof(*as));
    memcpy(n->assigns, as, (size_t)na * sizeof(*as));
    n->nassigns = na;
    free(w);
    free(as);
    if (!nw && !na && !n->redirs) {
        return nullptr;
    }
    return n;
}

static struct node *parse_command(struct parser *p) {
    p->alias_next = 0;
    while (try_alias(p)) {
    }
    struct token *t = peek(p);
    struct node *n = nullptr;
    if (t->t == T_LPAREN) {
        take(p);
        n = nnew(N_SUBSHELL);
        n->a = compound_list(p);
        if (take(p).t != T_RPAREN) {
            syntax(p, "expected )");
        }
    } else if (is_word(t, "{")) {
        take(p);
        n = nnew(N_GROUP);
        n->a = compound_list(p);
        expect_word(p, "}");
    } else if (is_word(t, "if")) {
        take(p);
        n = parse_if(p);
    } else if (is_word(t, "while") || is_word(t, "until")) {
        bool until = is_word(t, "until");
        take(p);
        n = nnew(until ? N_UNTIL : N_WHILE);
        n->a = compound_list(p);
        n->b = do_group(p);
    } else if (is_word(t, "for")) {
        take(p);
        n = parse_for(p);
    } else if (is_word(t, "case")) {
        take(p);
        n = parse_case(p);
    } else if (t->t == T_WORD && reserved(t->text) && strcmp(t->text, "!")) {
        char msg[64];
        snprintf(msg, sizeof(msg), "unexpected \"%s\"", t->text);
        syntax(p, msg);
    } else if (t->t == T_WORD && is_name(t->text) && !reserved(t->text)) {
        struct token name = take(p);
        if (peek(p)->t == T_LPAREN) {
            take(p);
            if (take(p).t != T_RPAREN) {
                syntax(p, "expected ) after function name");
            }
            linebreak(p);
            n = nnew(N_FUNC);
            n->name = name.text;
            n->a = parse_command(p);
            if (!n->a || n->a->type == N_SIMPLE || n->a->type == N_FUNC) {
                syntax(p, "expected compound command after function name");
            }
            return n;
        }
        untake(p, name);
        return parse_simple(p);
    } else {
        return parse_simple(p);
    }
    redirect_list(p, n);
    return n;
}

static struct node *parse_pipeline(struct parser *p) {
    bool bang = false;
    if (is_word(peek(p), "!")) {
        take(p);
        bang = true;
    }
    struct node **cmds = nullptr;
    int ncmds = 0;
    for (;;) {
        struct node *c = parse_command(p);
        if (!c) {
            if (ncmds || bang) {
                syntax(p, "expected command");
            }
            return nullptr;
        }
        cmds = xrealloc(cmds, (size_t)(ncmds + 1) * sizeof(*cmds));
        cmds[ncmds++] = c;
        if (peek(p)->t != T_PIPE) {
            break;
        }
        if (ncmds == 16) {
            free(cmds);
            syntax(p, "pipeline too long");
        }
        take(p);
        linebreak(p);
    }
    if (ncmds == 1 && !bang) {
        struct node *c = cmds[0];
        free(cmds);
        return c;
    }
    struct node *n = nnew(N_PIPE);
    n->cmds = anew((size_t)ncmds * sizeof(*cmds));
    memcpy(n->cmds, cmds, (size_t)ncmds * sizeof(*cmds));
    n->ncmds = ncmds;
    n->bang = bang;
    free(cmds);
    return n;
}

static struct node *parse_and_or(struct parser *p) {
    struct node *n = parse_pipeline(p);
    while (n && (peek(p)->t == T_AND || peek(p)->t == T_OR)) {
        struct node *op = nnew(take(p).t == T_AND ? N_AND : N_OR);
        linebreak(p);
        op->a = n;
        op->b = parse_pipeline(p);
        if (!op->b) {
            syntax(p, "expected command after && or ||");
        }
        n = op;
    }
    return n;
}

static struct node *parse_list(struct parser *p, int top) {
    struct node *list = nullptr;
    for (;;) {
        struct node *n = parse_and_or(p);
        if (!n) {
            break;
        }
        struct token *t = peek(p);
        if (t->t == T_AMP) {
            take(p);
            struct node *bg = nnew(N_BG);
            bg->a = n;
            n = bg;
        } else if (t->t == T_SEMI) {
            take(p);
        }
        if (list) {
            struct node *seq = nnew(N_SEQ);
            seq->a = list;
            seq->b = n;
            list = seq;
        } else {
            list = n;
        }
        t = peek(p);
        if (t->t == T_NEWLINE) {
            if (top) {
                break;
            }
            linebreak(p);
        }
        if (ends_list(peek(p)) || peek(p)->t == T_NEWLINE) {
            break;
        }
        if (peek(p)->t != T_WORD && peek(p)->t != T_REDIR &&
            peek(p)->t != T_LPAREN) {
            break;
        }
    }
    return list;
}

/*
 * expansion
 */

#define F_Q   1
#define F_E   2
#define F_BRK 4
#define F_NUL 8

struct xb {
    char *c;
    unsigned char *f;
    size_t n, cap;
    int at_empty;
};

static void xput(struct xb *b, char c, int f) {
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 64;
        b->c = xrealloc(b->c, b->cap);
        b->f = xrealloc(b->f, b->cap);
    }
    b->c[b->n] = c;
    b->f[b->n++] = (unsigned char)f;
}

static void xputs(struct xb *b, const char *s, int f) {
    while (*s) {
        xput(b, *s++, f);
    }
}

static void xfree(struct xb *b) {
    free(b->c);
    free(b->f);
}

#define X_ASSIGN 1
#define X_HERE   2

static void xscan(const char *s, size_t n, struct xb *b, int quoted, int mode);
static char *cmd_subst(const char *text);
static long arith(const char *expr);
static char *expand_str(const char *w, int mode);
static int run_string(const char *text, const char *name);

static size_t skip_to(const char *s, size_t n, size_t i, char close) {
    char open = close == ')' ? '(' : close == '}' ? '{' : 0;
    int depth = 1;
    for (size_t k = i + 1; k < n; k++) {
        char c = s[k];
        if (c == '\\' && k + 1 < n) {
            k++;
        } else if (close == '`') {
            if (c == '`') {
                return k;
            }
        } else if (c == '\'' && close != '"') {
            while (++k < n && s[k] != '\'') {
            }
        } else if (c == '"' && close != '"') {
            k = skip_to(s, n, k, '"');
        } else if (c == '"' && close == '"') {
            return k;
        } else if (c == '`') {
            k = skip_to(s, n, k, '`');
        } else if (c == '$' && k + 1 < n &&
                   (s[k + 1] == '(' || s[k + 1] == '{')) {
            k = skip_to(s, n, k + 1, s[k + 1] == '(' ? ')' : '}');
        } else if (open && c == open) {
            depth++;
        } else if (c == close && --depth == 0) {
            return k;
        }
    }
    return n;
}

static const char *ifs() {
    const char *v = var_get("IFS");
    return v ? v : " \t\n";
}

static char *positional(int i) {
    return i == 0 ? arg0 : i <= nparams ? params[i - 1] : nullptr;
}

static const char *param_value(const char *name, char *buf, size_t size) {
    if (!name[1] || isdigit((unsigned char)name[0])) {
        switch (name[0]) {
        case '?':
            snprintf(buf, size, "%d", last_status);
            return buf;
        case '$':
            snprintf(buf, size, "%d", (int)shell_pid);
            return buf;
        case '!':
            if (!last_bg) {
                return nullptr;
            }
            snprintf(buf, size, "%ld", last_bg);
            return buf;
        case '#':
            snprintf(buf, size, "%d", nparams);
            return buf;
        case '-': {
            size_t k = 0;
            const struct {
                int *on;
                char c;
            } opts[] = {{&opt_a, 'a'}, {&opt_C, 'C'}, {&opt_e, 'e'},
                        {&opt_f, 'f'}, {&opt_n, 'n'}, {&opt_u, 'u'},
                        {&opt_v, 'v'}, {&opt_x, 'x'}, {&opt_b, 'b'},
                        {&opt_h, 'h'}, {&opt_m, 'm'}, {&interactive, 'i'}};
            for (size_t i = 0;
                 i < sizeof(opts) / sizeof(opts[0]) && k + 1 < size; i++) {
                if (*opts[i].on) {
                    buf[k++] = opts[i].c;
                }
            }
            buf[k] = '\0';
            return buf;
        }
        }
        if (isdigit((unsigned char)name[0])) {
            return positional(atoi(name));
        }
    }
    return var_get(name);
}

static void put_value(struct xb *b, const char *v, bool quoted) {
    xputs(b, v, quoted ? F_Q : F_E);
}

static void put_params(struct xb *b, char which, bool quoted) {
    if (which == '@' && quoted) {
        if (!nparams) {
            b->at_empty = 1;
        }
        for (int i = 0; i < nparams; i++) {
            if (i) {
                xput(b, '\0', F_BRK);
            }
            xputs(b, params[i], F_Q);
            if (!params[i][0]) {
                xput(b, '\0', F_NUL);
            }
        }
        return;
    }
    if (quoted) {
        const char *sep = ifs();
        for (int i = 0; i < nparams; i++) {
            if (i && *sep) {
                xput(b, *sep, F_Q);
            }
            xputs(b, params[i], F_Q);
        }
        return;
    }
    for (int i = 0; i < nparams; i++) {
        if (i) {
            xput(b, '\0', F_BRK);
        }
        xputs(b, params[i], F_E);
    }
}

static char *xjoin(struct xb *b) {
    struct str s = {0};
    sadd(&s, "", 0);
    for (size_t i = 0; i < b->n; i++) {
        if (b->f[i] & F_BRK) {
            sputc(&s, ' ');
        } else if (!(b->f[i] & F_NUL)) {
            sputc(&s, b->c[i]);
        }
    }
    return s.s;
}

static char *xpattern(struct xb *b) {
    struct str s = {0};
    sadd(&s, "", 0);
    for (size_t i = 0; i < b->n; i++) {
        if (b->f[i] & (F_BRK | F_NUL)) {
            continue;
        }
        char c = b->c[i];
        if ((b->f[i] & F_Q) && strchr("*?[]\\", c)) {
            sputc(&s, '\\');
        }
        sputc(&s, c);
    }
    return s.s;
}

static struct xb xsub(const char *s, size_t n, bool quoted) {
    struct xb b = {0};
    xscan(s, n, &b, quoted, 0);
    return b;
}

static char *trim(const char *v, const char *pat, bool suffix, bool largest) {
    size_t n = strlen(v);
    char *cp = xstrdup(v);
    char *res = nullptr;
    for (size_t k = 0; k <= n && !res; k++) {
        size_t len = largest ? n - k : k;
        if (!suffix) {
            char save = cp[len];
            cp[len] = '\0';
            if (fnmatch(pat, cp, 0) == 0) {
                cp[len] = save;
                res = xstrdup(v + len);
            }
            cp[len] = save;
        } else if (fnmatch(pat, v + n - len, 0) == 0) {
            res = xstrdup(v);
            res[n - len] = '\0';
        }
    }
    free(cp);
    return res ? res : xstrdup(v);
}

static void put_word(const char *w, size_t n, struct xb *b, bool quoted) {
    if (quoted) {
        xscan(w, n, b, 1, 0);
        return;
    }
    struct xb t = {0};
    xscan(w, n, &t, 0, 0);
    for (size_t i = 0; i < t.n; i++) {
        xput(b, t.c[i], t.f[i] ? t.f[i] : F_E);
    }
    b->at_empty |= t.at_empty;
    xfree(&t);
}

static void param_braced(const char *s, size_t n, struct xb *b, bool quoted) {
    char buf[64];
    char name[256];
    size_t i = 0;
    int length = 0;
    if (n > 1 && s[0] == '#' && !strchr(":-=?+%#", s[1])) {
        length = 1;
        i = 1;
    } else if (n > 1 && s[0] == '#' && s[1] == '#') {
        length = 1;
        i = 1;
    }
    size_t start = i;
    if (i < n && (isalpha((unsigned char)s[i]) || s[i] == '_')) {
        while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_')) {
            i++;
        }
    } else if (i < n && isdigit((unsigned char)s[i])) {
        while (i < n && isdigit((unsigned char)s[i])) {
            i++;
        }
    } else if (i < n && strchr("@*#?-$!0", s[i])) {
        i++;
    } else {
        fail("${%.*s}: bad substitution", (int)n, s);
    }
    if (i - start >= sizeof(name)) {
        fail("${...}: name too long");
    }
    memcpy(name, s + start, i - start);
    name[i - start] = '\0';
    bool all = !strcmp(name, "@") || !strcmp(name, "*");

    if (length) {
        if (i != n) {
            fail("${%.*s}: bad substitution", (int)n, s);
        }
        const char *v = param_value(name, buf, sizeof(buf));
        if (!v && opt_u && !all) {
            fail("%s: parameter not set", name);
        }
        char num[24];
        snprintf(num, sizeof(num), "%zu",
                 all ? (size_t)nparams
                 : v ? strlen(v)
                     : 0);
        put_value(b, num, quoted);
        return;
    }
    if (i == n) {
        const char *v = all ? nullptr : param_value(name, buf, sizeof(buf));
        if (all) {
            put_params(b, name[0], quoted);
        } else if (v) {
            put_value(b, v, quoted);
        } else if (opt_u) {
            fail("%s: parameter not set", name);
        }
        return;
    }

    bool colon = s[i] == ':';
    i += colon;
    if (i >= n) {
        fail("${%.*s}: bad substitution", (int)n, s);
    }
    char op = s[i++];
    bool twice = false;
    if ((op == '%' || op == '#') && !colon && i < n && s[i] == op) {
        twice = true;
        i++;
    }
    const char *word = s + i;
    size_t wlen = n - i;
    const char *v =
        all ? (nparams ? "x" : nullptr) : param_value(name, buf, sizeof(buf));
    bool set = v && (!colon || *v || (all && nparams));
    if (all && nparams && colon) {
        set = nparams > 1 || params[0][0];
    }

    switch (op) {
    case '-':
    case '=':
        if (set) {
            if (all) {
                put_params(b, name[0], quoted);
            } else {
                put_value(b, v, quoted);
            }
            return;
        }
        if (op == '-') {
            put_word(word, wlen, b, quoted);
            return;
        }
        if (!is_name(name)) {
            fail("${%s=...}: cannot assign to it", name);
        }
        {
            struct xb w = xsub(word, wlen, 1);
            char *val = xjoin(&w);
            xfree(&w);
            var_set(name, val, 0);
            put_value(b, val, quoted);
            free(val);
        }
        return;
    case '?':
        if (set) {
            if (all) {
                put_params(b, name[0], quoted);
            } else {
                put_value(b, v, quoted);
            }
            return;
        }
        {
            struct xb w = xsub(word, wlen, 1);
            char *msg = xjoin(&w);
            xfree(&w);
            fail("%s: %s", name, *msg ? msg : "parameter null or not set");
            ;
        }
    case '+':
        if (set) {
            put_word(word, wlen, b, quoted);
        }
        return;
    case '%':
    case '#': {
        if (colon) {
            fail("${%.*s}: bad substitution", (int)n, s);
        }
        if (!v && !all) {
            if (opt_u) {
                fail("%s: parameter not set", name);
            }
            return;
        }
        struct xb w = xsub(word, wlen, 0);
        char *pat = xpattern(&w);
        xfree(&w);
        if (all) {
            char **old = params;
            char **cut = xmalloc((size_t)(nparams + 1) * sizeof(*cut));
            for (int k = 0; k < nparams; k++) {
                cut[k] = trim(old[k], pat, op == '%', twice);
            }
            params = cut;
            put_params(b, name[0], quoted);
            params = old;
            for (int k = 0; k < nparams; k++) {
                free(cut[k]);
            }
            free(cut);
            free(pat);
            return;
        }
        char *r = trim(v, pat, op == '%', twice);
        put_value(b, r, quoted);
        free(pat);
        free(r);
        return;
    }
    }
    fail("${%.*s}: bad substitution", (int)n, s);
}

static void dollar(const char *s, size_t n, size_t *i, struct xb *b,
                   bool quoted) {
    size_t k = *i + 1;
    char buf[64];
    if (k >= n) {
        xput(b, '$', quoted ? F_Q : 0);
        *i = k;
        return;
    }
    char c = s[k];
    if (c == '{') {
        size_t end = skip_to(s, n, k, '}');
        param_braced(s + k + 1, end - k - 1, b, quoted);
        *i = end + 1;
        return;
    }
    if (c == '(' && k + 1 < n && s[k + 1] == '(') {
        size_t end = skip_to(s, n, k, ')');
        struct xb e = xsub(s + k + 2, end - k - 3, 1);
        char *txt = xjoin(&e);
        xfree(&e);
        snprintf(buf, sizeof(buf), "%ld", arith(txt));
        free(txt);
        put_value(b, buf, quoted);
        *i = end + 1;
        return;
    }
    if (c == '(') {
        size_t end = skip_to(s, n, k, ')');
        char *text = strndup(s + k + 1, end - k - 1);
        char *out = cmd_subst(text);
        free(text);
        put_value(b, out, quoted);
        free(out);
        *i = end + 1;
        return;
    }
    char name[256];
    if (isalpha((unsigned char)c) || c == '_') {
        size_t e = k;
        while (e < n && (isalnum((unsigned char)s[e]) || s[e] == '_')) {
            e++;
        }
        size_t len = e - k < sizeof(name) - 1 ? e - k : sizeof(name) - 1;
        memcpy(name, s + k, len);
        name[len] = '\0';
        const char *v = var_get(name);
        if (v) {
            put_value(b, v, quoted);
        } else if (opt_u) {
            fail("%s: parameter not set", name);
        }
        *i = e;
        return;
    }
    if (c == '@' || c == '*') {
        put_params(b, c, quoted);
        *i = k + 1;
        return;
    }
    if (isdigit((unsigned char)c) || strchr("?$!#-", c)) {
        name[0] = c;
        name[1] = '\0';
        const char *v = param_value(name, buf, sizeof(buf));
        if (v) {
            put_value(b, v, quoted);
        } else if (opt_u) {
            fail("$%c: parameter not set", c);
        }
        *i = k + 1;
        return;
    }
    xput(b, '$', quoted ? F_Q : 0);
    *i = k;
}

static void tilde(const char *s, size_t n, size_t *i, struct xb *b, int mode) {
    size_t e = *i + 1;
    while (e < n && s[e] != '/' && !(mode & X_ASSIGN && s[e] == ':')) {
        if (strchr("'\"\\$`", s[e])) {
            xput(b, '~', 0);
            (*i)++;
            return;
        }
        e++;
    }
    const char *home = nullptr;
    if (e == *i + 1) {
        home = var_get("HOME");
    } else {
        char *user = strndup(s + *i + 1, e - *i - 1);
        struct passwd *pw = getpwnam(user);
        free(user);
        home = pw ? pw->pw_dir : nullptr;
    }
    if (!home) {
        xput(b, '~', 0);
        (*i)++;
        return;
    }
    xputs(b, home, F_Q);
    *i = e;
}

static void xscan(const char *s, size_t n, struct xb *b, int quoted, int mode) {
    for (size_t i = 0; i < n;) {
        char c = s[i];
        if (c == '\'' && !quoted) {
            size_t end = i + 1;
            while (end < n && s[end] != '\'') {
                end++;
            }
            if (end == i + 1) {
                xput(b, 0, F_NUL);
            }
            for (size_t k = i + 1; k < end; k++) {
                xput(b, s[k], F_Q);
            }
            i = end + 1;
        } else if (c == '"' && !quoted) {
            size_t end = skip_to(s, n, i, '"');
            size_t before = b->n;
            int was = b->at_empty;
            b->at_empty = 0;
            xscan(s + i + 1, end - i - 1, b, 1, mode);
            if (b->n == before && !b->at_empty) {
                xput(b, 0, F_NUL);
            }
            b->at_empty |= was;
            i = end + 1;
        } else if (c == '\\') {
            if (i + 1 >= n) {
                xput(b, '\\', F_Q);
                i++;
            } else if (!quoted) {
                xput(b, s[i + 1], F_Q);
                i += 2;
            } else if (strchr((mode & X_HERE) ? "$`\\\n" : "$`\"\\\n",
                              s[i + 1])) {
                if (s[i + 1] != '\n') {
                    xput(b, s[i + 1], F_Q);
                }
                i += 2;
            } else {
                xput(b, '\\', F_Q);
                i++;
            }
        } else if (c == '$') {
            dollar(s, n, &i, b, quoted);
        } else if (c == '`') {
            size_t end = skip_to(s, n, i, '`');
            struct str t = {0};
            sadd(&t, "", 0);
            for (size_t k = i + 1; k < end; k++) {
                if (s[k] == '\\' && k + 1 < end &&
                    (strchr("$`\\", s[k + 1]) || (quoted && s[k + 1] == '"'))) {
                    k++;
                }
                sputc(&t, s[k]);
            }
            char *out = cmd_subst(t.s);
            free(t.s);
            put_value(b, out, quoted);
            free(out);
            i = end + 1;
        } else if (c == '~' && !quoted &&
                   (i == 0 || ((mode & X_ASSIGN) &&
                               (s[i - 1] == ':' || s[i - 1] == '=')))) {
            tilde(s, n, &i, b, mode);
        } else {
            xput(b, c, quoted ? F_Q : 0);
            i++;
        }
    }
}

/*
 * fields
 */

struct fields {
    char **v;
    int n;
};

static void add_field(struct fields *f, char *s) {
    f->v = xrealloc(f->v, (size_t)(f->n + 2) * sizeof(*f->v));
    f->v[f->n++] = s;
    f->v[f->n] = nullptr;
}

static void free_fields(struct fields *f) {
    for (int i = 0; i < f->n; i++) {
        free(f->v[i]);
    }
    free(f->v);
    f->v = nullptr;
    f->n = 0;
}

static void glob_field(struct xb *b, size_t from, size_t to,
                       struct fields *out) {
    struct str lit = {0}, pat = {0};
    sadd(&lit, "", 0);
    sadd(&pat, "", 0);
    int magic = 0;
    for (size_t i = from; i < to; i++) {
        if (b->f[i] & (F_NUL | F_BRK)) {
            continue;
        }
        char c = b->c[i];
        sputc(&lit, c);
        if (b->f[i] & F_Q) {
            if (strchr("*?[]\\", c)) {
                sputc(&pat, '\\');
            }
        } else if (c == '*' || c == '?' || c == '[') {
            magic = 1;
        }
        sputc(&pat, c);
    }
    glob_t g;
    if (magic && !opt_f && glob(pat.s, 0, nullptr, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            add_field(out, xstrdup(g.gl_pathv[i]));
        }
        globfree(&g);
        free(lit.s);
    } else {
        add_field(out, lit.s);
    }
    free(pat.s);
}

static void split(struct xb *b, struct fields *out) {
    const char *sep = ifs();
    size_t start = 0;
    int have = 0;
    for (size_t i = 0; i <= b->n;) {
        if (i == b->n) {
            if (have) {
                glob_field(b, start, i, out);
            }
            break;
        }
        int f = b->f[i];
        if (f & F_BRK) {
            if (have || !b->at_empty) {
                if (have) {
                    glob_field(b, start, i, out);
                }
            }
            start = ++i;
            have = 0;
            continue;
        }
        if ((f & F_E) && *sep && strchr(sep, b->c[i]) && b->c[i]) {
            size_t end = i;
            int ws = isspace((unsigned char)b->c[i]);
            while (end < b->n && (b->f[end] & F_E) && strchr(sep, b->c[end]) &&
                   b->c[end] && isspace((unsigned char)b->c[end])) {
                end++;
            }
            if (end < b->n && (b->f[end] & F_E) && b->c[end] &&
                strchr(sep, b->c[end]) && !isspace((unsigned char)b->c[end])) {
                ws = 0;
                end++;
                while (end < b->n && (b->f[end] & F_E) && b->c[end] &&
                       strchr(sep, b->c[end]) &&
                       isspace((unsigned char)b->c[end])) {
                    end++;
                }
            }
            if (have || !ws) {
                if (have) {
                    glob_field(b, start, i, out);
                } else {
                    add_field(out, xstrdup(""));
                }
            }
            start = i = end;
            have = 0;
            continue;
        }
        have = 1;
        i++;
    }
}

static void expand_fields(const char *w, struct fields *out) {
    struct xb b = {0};
    xscan(w, strlen(w), &b, 0, 0);
    split(&b, out);
    xfree(&b);
}

static char *expand_str(const char *w, int mode) {
    struct xb b = {0};
    xscan(w, strlen(w), &b, (mode & X_HERE) != 0, mode);
    char *s = xjoin(&b);
    xfree(&b);
    return s;
}

static char *expand_pattern(const char *w) {
    struct xb b = {0};
    xscan(w, strlen(w), &b, 0, 0);
    char *s = xpattern(&b);
    xfree(&b);
    return s;
}

/*
 * arithmetic
 */

struct ar {
    const char *p;
    int noeval;
};

static long ar_assign(struct ar *a);

static void ar_space(struct ar *a) {
    while (isspace((unsigned char)*a->p)) {
        a->p++;
    }
}

static int ar_op(struct ar *a, const char *op) {
    ar_space(a);
    size_t n = strlen(op);
    if (strncmp(a->p, op, n)) {
        return 0;
    }

    char next = a->p[n];
    if ((n == 1 && strchr("<>&|=!", op[0]) && next == '=' && op[0] != '=' &&
         op[0] != '!') ||
        (n == 1 && (op[0] == '<' || op[0] == '>') && next == op[0]) ||
        (n == 1 && (op[0] == '&' || op[0] == '|') && next == op[0]) ||
        (n == 1 && op[0] == '=' && next == '=') ||
        (n == 1 && op[0] == '!' && next == '=') ||
        (n == 1 && strchr("*/%+-^", op[0]) && next == '=')) {
        return 0;
    }
    if (n == 2 && (op[0] == '<' || op[0] == '>') && op[1] == op[0] &&
        next == '=') {
        return 0;
    }
    a->p += n;
    return 1;
}

static long ar_number(const char *s, const char **end) {
    errno = 0;
    long v = strtol(s, (char **)end, 0);
    return v;
}

static long var_number(const char *name) {
    const char *v = var_get(name);
    if (!v || !*v) {
        if (!v && opt_u) {
            fail("%s: parameter not set", name);
        }
        return 0;
    }
    const char *end;
    while (isspace((unsigned char)*v)) {
        v++;
    }
    long n = ar_number(v, &end);
    while (isspace((unsigned char)*end)) {
        end++;
    }
    if (*end) {
        fail("%s: not a number: %s", name, v);
    }
    return n;
}

static long ar_primary(struct ar *a) {
    ar_space(a);
    if (ar_op(a, "(")) {
        long v = ar_assign(a);
        if (!ar_op(a, ")")) {
            fail("arithmetic: expected )");
        }
        return v;
    }
    if (isdigit((unsigned char)*a->p)) {
        const char *end;
        long v = ar_number(a->p, &end);
        if (isalnum((unsigned char)*end)) {
            fail("arithmetic: bad number");
        }
        a->p = end;
        return v;
    }
    if (isalpha((unsigned char)*a->p) || *a->p == '_') {
        const char *s = a->p;
        while (isalnum((unsigned char)*a->p) || *a->p == '_') {
            a->p++;
        }
        char *name = strndup(s, (size_t)(a->p - s));
        long v = var_number(name);
        free(name);
        return v;
    }
    fail("arithmetic: syntax error near \"%s\"", a->p);
}

static long ar_unary(struct ar *a) {
    if (ar_op(a, "!")) {
        return !ar_unary(a);
    }
    if (ar_op(a, "~")) {
        return ~ar_unary(a);
    }
    if (ar_op(a, "-")) {
        return -ar_unary(a);
    }
    if (ar_op(a, "+")) {
        return ar_unary(a);
    }
    return ar_primary(a);
}

static long ar_binary(struct ar *a, int level);

static const char *const levels[][5] = {
    {"||"},
    {"&&"},
    {"|"},
    {"^"},
    {"&"},
    {"==", "!="},
    {"<=", ">=", "<", ">"},
    {"<<", ">>"},
    {"+", "-"},
    {"*", "/", "%"},
};
#define NLEVELS ((int)(sizeof(levels) / sizeof(*levels)))

static long ar_apply(struct ar *a, const char *op, long l, long r) {
    if (!strcmp(op, "/") || !strcmp(op, "%")) {
        if (!r) {
            if (a->noeval) {
                return 0;
            }
            fail("arithmetic: division by zero");
        }
        if (l == LONG_MIN && r == -1) {
            return op[0] == '/' ? l : 0;
        }
        return op[0] == '/' ? l / r : l % r;
    }
    switch (op[0]) {
    case '*':
        return (long)((unsigned long)l * (unsigned long)r);
    case '+':
        return (long)((unsigned long)l + (unsigned long)r);
    case '-':
        return (long)((unsigned long)l - (unsigned long)r);
    case '<':
        return op[1] == '<'   ? (long)((unsigned long)l << (r & 63))
               : op[1] == '=' ? l <= r
                              : l < r;
    case '>':
        return op[1] == '>' ? l >> (r & 63) : op[1] == '=' ? l >= r : l > r;
    case '=':
        return l == r;
    case '!':
        return l != r;
    case '&':
        return l & r;
    case '^':
        return l ^ r;
    case '|':
        return l | r;
    }
    return 0;
}

static long ar_binary(struct ar *a, int level) {
    if (level == NLEVELS) {
        return ar_unary(a);
    }
    long l = ar_binary(a, level + 1);
    for (;;) {
        const char *op = nullptr;
        for (int k = 0; k < 5 && levels[level][k]; k++) {
            if (ar_op(a, levels[level][k])) {
                op = levels[level][k];
                break;
            }
        }
        if (!op) {
            return l;
        }
        if (!strcmp(op, "&&") || !strcmp(op, "||")) {
            int skip = op[0] == '&' ? !l : !!l;
            a->noeval += skip;
            long r = ar_binary(a, level + 1);
            a->noeval -= skip;
            l = op[0] == '&' ? (l && r) : (l || r);
            continue;
        }
        l = ar_apply(a, op, l, ar_binary(a, level + 1));
    }
}

static long ar_cond(struct ar *a) {
    long c = ar_binary(a, 0);
    if (!ar_op(a, "?")) {
        return c;
    }
    a->noeval += !c;
    long t = ar_assign(a);
    a->noeval -= !c;
    if (!ar_op(a, ":")) {
        fail("arithmetic: expected :");
    }
    a->noeval += !!c;
    long f = ar_cond(a);
    a->noeval -= !!c;
    return c ? t : f;
}

static long ar_assign(struct ar *a) {
    ar_space(a);
    const char *save = a->p;
    if (isalpha((unsigned char)*a->p) || *a->p == '_') {
        const char *s = a->p;
        while (isalnum((unsigned char)*a->p) || *a->p == '_') {
            a->p++;
        }
        size_t len = (size_t)(a->p - s);
        ar_space(a);
        static const char *const ops[] = {
            "<<=", ">>=", "*=", "/=", "%=", "+=", "-=", "&=", "^=", "|=", "="};
        for (size_t k = 0; k < sizeof(ops) / sizeof(*ops); k++) {
            size_t ol = strlen(ops[k]);
            if (!strncmp(a->p, ops[k], ol) && !(ol == 1 && a->p[1] == '=')) {
                a->p += ol;
                char *name = strndup(s, len);
                long r = ar_assign(a);
                long v = r;
                if (ol > 1) {
                    char op[3] = {
                        ops[k][0],
                        ops[k][0] == '<' || ops[k][0] == '>' ? ops[k][1] : 0,
                        0};
                    v = ar_apply(a, op, var_number(name), r);
                }
                if (!a->noeval) {
                    char num[24];
                    snprintf(num, sizeof(num), "%ld", v);
                    var_set(name, num, 0);
                }
                free(name);
                return v;
            }
        }
        a->p = save;
    }
    return ar_cond(a);
}

static long arith(const char *expr) {
    struct ar a = {expr, 0};
    long v = ar_assign(&a);
    ar_space(&a);
    if (*a.p) {
        fail("arithmetic: syntax error near \"%s\"", a.p);
    }
    return v;
}

/*
 * traps
 */

static char *traps[NSIG];
static volatile int trap_pending[NSIG];
static int exit_trap_done;
static pid_t exit_trap_pid;

static void on_trap(int sig) { trap_pending[sig] = 1; }
static void on_sigint(int sig) {
    (void)sig;
    got_sigint = 1;
}

static void run_traps(void) {
    for (int sig = 1; sig < NSIG; sig++) {
        if (trap_pending[sig] && traps[sig]) {
            trap_pending[sig] = 0;
            int save = last_status;
            run_string(traps[sig], "trap");
            last_status = save;
        }
    }
}

static void child_signals(void) {
    int dfl[] = {SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU, SIGCHLD};
    for (size_t i = 0; i < sizeof(dfl) / sizeof(*dfl); i++) {
        if (!traps[dfl[i]] || traps[dfl[i]][0]) {
            signal(dfl[i], SIG_DFL);
        }
    }
    for (int sig = 1; sig < NSIG; sig++) {
        if (traps[sig] && traps[sig][0]) {
            signal(sig, SIG_DFL);
            free(traps[sig]);
            traps[sig] = nullptr;
        }
    }
}

static void sh_exit(int status) {
    if (!exit_trap_done && traps[0] && exit_trap_pid == getpid()) {
        exit_trap_done = 1;
        last_status = status;
        run_string(traps[0], "trap");
    }
    fflush(nullptr);
    exit(status & 0xff);
}

/*
 * jobs
 */

#define JOBS 32

struct job {
    int used, stopped, done, notified;
    pid_t pgid;
    pid_t pids[16];
    int npids, running;
    int status;
    int failed, failed_at;
    char text[80];
};

static struct job jobs[JOBS];
static pid_t shell_pgid;
static struct termios shell_modes;

static struct job *job_of(pid_t pid) {
    for (int i = 0; i < JOBS; i++) {
        for (int k = 0; jobs[i].used && k < jobs[i].npids; k++) {
            if (jobs[i].pids[k] == pid) {
                return &jobs[i];
            }
        }
    }
    return nullptr;
}

static struct job *job_new(const char *text) {
    for (int i = 0; i < JOBS; i++) {
        if (!jobs[i].used) {
            jobs[i] = (struct job){.used = 1};
            snprintf(jobs[i].text, sizeof(jobs[i].text), "%s",
                     text ? text : "");
            return &jobs[i];
        }
    }
    fail("too many jobs");
}

static int status_of(int st) {
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static void note(pid_t pid, int st) {
    struct job *j = job_of(pid);
    if (!j) {
        return;
    }
    if (WIFSTOPPED(st)) {
        j->stopped = 1;
        return;
    }
    if (WIFCONTINUED(st)) {
        j->stopped = 0;
        return;
    }
    if (pid == j->pids[j->npids - 1]) {
        j->status = st;
    }
    for (int k = 0; k < j->npids; k++) {
        if (j->pids[k] == pid && status_of(st) && k + 1 > j->failed_at) {
            j->failed = st, j->failed_at = k + 1;
        }
    }
    if (--j->running == 0) {
        j->done = 1;
    }
}

static int wait_job(struct job *j, int fg) {
    if (fg && job_control) {
        tcsetpgrp(STDIN_FILENO, j->pgid);
    }
    while (!j->done && !j->stopped) {
        int st;
        pid_t pid = waitpid(-1, &st, job_control ? WUNTRACED : 0);
        if (pid < 0) {
            if (errno == EINTR) {
                run_traps();
                continue;
            }
            j->done = 1;
            break;
        }
        note(pid, st);
    }
    if (fg && job_control) {
        tcsetpgrp(STDIN_FILENO, shell_pgid);
        tcsetattr(STDIN_FILENO, TCSADRAIN, &shell_modes);
    }
    if (j->stopped) {
        fprintf(stderr, "\n[%d]+  Stopped  %s\n", (int)(j - jobs) + 1, j->text);
        return 128 + SIGTSTP;
    }
    int st = opt_pipefail && j->failed_at ? j->failed : j->status;
    if (interactive && WIFSIGNALED(st) && WTERMSIG(st) != SIGINT &&
        WTERMSIG(st) != SIGPIPE) {
        fprintf(stderr, "%s\n", strsignal(WTERMSIG(st)));
    }
    j->used = 0;
    return status_of(st);
}

static void reap(int announce) {
    int st;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG | WUNTRACED | WCONTINUED)) > 0) {
        note(pid, st);
    }
    for (int i = 0; i < JOBS; i++) {
        struct job *j = &jobs[i];
        if (j->used && j->done) {
            if (announce) {
                fprintf(stderr, "[%d]+  Done  %s\n", i + 1, j->text);
            }
            j->used = 0;
        }
    }
}

static pid_t fork_child(struct job *j, int fg) {
    fflush(nullptr);
    pid_t pid = fork();
    if (pid < 0) {
        fail("fork: %s", strerror(errno));
    }
    if (pid == 0) {
        if (job_control) {
            setpgid(0, j->pgid);
            if (fg) {
                tcsetpgrp(STDIN_FILENO, j->pgid ? j->pgid : getpid());
            }
        }
        in_child = 1;
        job_control = 0;
        interactive = 0;
        on_error = nullptr;
        child_signals();
        return 0;
    }
    if (!j->pgid) {
        j->pgid = pid;
    }
    if (job_control) {
        setpgid(pid, j->pgid);
    }
    j->pids[j->npids++] = pid;
    j->running++;
    return pid;
}

/*
 * redirection
 */

struct saved {
    int fd, copy;
};

struct saves {
    struct saved v[16];
    int n;
};

static int here_fd(struct redir *r) {
    char *body = r->here_raw ? xstrdup(r->here ? r->here : "")
                             : expand_str(r->here ? r->here : "", X_HERE);
    static int n;
    for (const char *dir = "/dev/shm", *tries[] = {"/dev/shm", "/tmp", nullptr},
                    **t = tries;
         *t; dir = *++t) {
        char path[64];
        snprintf(path, sizeof(path), "%s/.sh-here-%d-%d", dir, (int)getpid(),
                 n++);
        int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) {
            continue;
        }
        unlink(path);
        size_t len = strlen(body);
        if (write(fd, body, len) != (ssize_t)len) {
            close(fd);
            continue;
        }
        free(body);
        lseek(fd, 0, SEEK_SET);
        return fd;
    }
    free(body);
    fail("cannot make a here-document");
}

static void save_fd(struct saves *sv, int fd) {
    if (!sv) {
        return;
    }
    for (int i = 0; i < sv->n; i++) {
        if (sv->v[i].fd == fd) {
            return;
        }
    }
    if (sv->n < 16) {
        sv->v[sv->n].fd = fd;
        sv->v[sv->n].copy = fcntl(fd, F_DUPFD_CLOEXEC, 10);
        sv->n++;
    }
}

static void restore(struct saves *sv) {
    fflush(nullptr);
    while (sv->n) {
        struct saved *s = &sv->v[--sv->n];
        if (s->copy >= 0) {
            dup2(s->copy, s->fd);
            close(s->copy);
        } else {
            close(s->fd);
        }
    }
}

static void redirect_(struct redir *r, struct saves *sv);

static void redirect(struct redir *r, struct saves *sv, int special) {
    int code = fail_code, fatal = fail_fatal;
    jmp_buf jb, *outer = on_error;
    fail_code = 1;
    fail_fatal = special;
    on_error = &jb;
    if (setjmp(jb)) {
        on_error = outer;
        fail_code = code;
        fail_fatal = fatal;
        if (outer) {
            longjmp(*outer, 1);
        }
        sh_exit(last_status);
    }
    redirect_(r, sv);
    on_error = outer;
    fail_code = code;
    fail_fatal = fatal;
}

static void redirect_(struct redir *r, struct saves *sv) {
    for (; r; r = r->next) {
        int fd;
        if (r->op == R_HERE) {
            fd = here_fd(r);
        } else {
            char *w = expand_str(r->word, 0);
            if (r->op == R_DUPIN || r->op == R_DUPOUT) {
                if (!strcmp(w, "-")) {
                    free(w);
                    save_fd(sv, r->fd);
                    close(r->fd);
                    continue;
                }
                char *end;
                long n = strtol(w, &end, 10);
                if (*end || !*w || n < 0 || fcntl((int)n, F_GETFD) < 0) {
                    fail("%s: bad file descriptor", w);
                }
                free(w);
                save_fd(sv, r->fd);
                if (n != r->fd) {
                    dup2((int)n, r->fd);
                }
                continue;
            }
            int flags = r->op == R_IN       ? O_RDONLY
                        : r->op == R_RDWR   ? O_RDWR | O_CREAT
                        : r->op == R_APPEND ? O_WRONLY | O_CREAT | O_APPEND
                                            : O_WRONLY | O_CREAT | O_TRUNC;
            if (r->op == R_OUT && opt_C) {
                struct stat st;
                if (stat(w, &st) == 0) {
                    if (S_ISREG(st.st_mode)) {
                        fail("%s: cannot overwrite existing file", w);
                    }
                } else {
                    flags |= O_EXCL;
                }
            }
            fd = open(w, flags, 0666);
            if (fd < 0) {
                int e = errno;
                char msg[PATH_MAX + 64];
                snprintf(msg, sizeof(msg), "%s: %s", w, strerror(e));
                free(w);
                fail("%s", msg);
            }
            free(w);
        }
        save_fd(sv, r->fd);
        if (fd != r->fd) {
            dup2(fd, r->fd);
            close(fd);
        } else {
            fcntl(fd, F_SETFD, 0);
        }
    }
}

/*
 * execution
 */

static int run(struct node *n, int nofork);

enum { B_NONE, B_SPECIAL, B_REGULAR };

typedef int (*builtin_fn)(int argc, char **argv);
static int b_exec(int argc, char **argv);
static int builtin_kind(const char *name, builtin_fn *fn);
static const char *find_path(const char *name, char *buf);

static void trace(char **argv, int argc, char **assigns, int na) {
    const char *ps4 = var_get("PS4");
    fputs(ps4 ? ps4 : "+ ", stderr);
    for (int i = 0; i < na; i++) {
        fprintf(stderr, "%s%s", i ? " " : "", assigns[i]);
    }
    for (int i = 0; i < argc; i++) {
        fprintf(stderr, "%s%s", i || na ? " " : "", argv[i]);
    }
    fputc('\n', stderr);
}

[[noreturn]] static void exec_command(char **argv, char **env) {
    char buf[PATH_MAX];
    const char *path = strchr(argv[0], '/') ? argv[0] : find_path(argv[0], buf);
    if (!path) {
        fprintf(stderr, "sh: %s: not found\n", argv[0]);
        _exit(127);
    }
    execve(path, argv, env);
    int e = errno;
    if (e == ENOEXEC) {
        int argc = 0;
        while (argv[argc]) {
            argc++;
        }
        char **v = xmalloc((size_t)(argc + 2) * sizeof(*v));
        v[0] = "sh";
        v[1] = (char *)path;
        for (int i = 1; i <= argc; i++) {
            v[i + 1] = argv[i];
        }
        execve("/bin/sh", v, env);
    }
    fprintf(stderr, "sh: %s: %s\n", argv[0], strerror(e));
    _exit(e == ENOENT ? 127 : 126);
}

static void describe_into(struct node *n, char *buf, size_t size) {
    static const char *const kw[] = {
        [N_SUBSHELL] = "( ... )", [N_GROUP] = "{ ... }",   [N_IF] = "if ...",
        [N_WHILE] = "while ...",  [N_UNTIL] = "until ...", [N_FOR] = "for ...",
        [N_CASE] = "case ...",    [N_FUNC] = "function"};
    buf[0] = '\0';
    if (n->type == N_SIMPLE) {
        for (int i = 0; i < n->nwords; i++) {
            size_t len = strlen(buf);
            snprintf(buf + len, size - len, "%s%s", i ? " " : "", n->words[i]);
        }
    } else if (n->type == N_PIPE) {
        for (int i = 0; i < n->ncmds; i++) {
            char part[80];
            size_t len = strlen(buf);
            describe_into(n->cmds[i], part, sizeof(part));
            snprintf(buf + len, size - len, "%s%s", i ? " | " : "", part);
        }
    } else if (n->type < (int)(sizeof(kw) / sizeof(*kw)) && kw[n->type]) {
        snprintf(buf, size, "%s", kw[n->type]);
    }
}

static const char *describe(struct node *n) {
    static char buf[80];
    describe_into(n, buf, sizeof(buf));
    return buf;
}

static int run_function(struct func *f, int argc, char **argv) {
    char **sp = params;
    int sn = nparams;
    params = argv + 1;
    nparams = argc - 1;
    func_depth++;
    int st = run(f->body, 0);
    func_depth--;
    if (returning) {
        returning = 0;
        st = last_status;
    }
    params = sp;
    nparams = sn;
    return st;
}

struct restore_var {
    char *name, *value;
    int had, flags;
};

static int run_simple(struct node *n, int nofork) {
    int ran = substs;
    struct fields f = {0};
    for (int i = 0; i < n->nwords; i++) {
        expand_fields(n->words[i], &f);
    }
    char **as = xmalloc((size_t)(n->nassigns + 1) * sizeof(*as));
    for (int i = 0; i < n->nassigns; i++) {
        as[i] = expand_str(n->assigns[i], X_ASSIGN);
    }
    if (opt_x && (f.n || n->nassigns)) {
        trace(f.v, f.n, as, n->nassigns);
    }
    int st = 0;

    if (!f.n) {
        struct saves sv = {0};
        jmp_buf jb, *outer = on_error;
        on_error = &jb;
        if (setjmp(jb) == 0) {
            redirect(n->redirs, &sv, 0);
        } else {
            on_error = outer;
            restore(&sv);
            for (int i = 0; i < n->nassigns; i++) {
                free(as[i]);
            }
            free(as);
            return last_status ? last_status : 1;
        }
        on_error = outer;
        restore(&sv);
        for (int i = 0; i < n->nassigns; i++) {
            char *eq = strchr(as[i], '=');
            *eq = '\0';
            st |= var_set(as[i], eq + 1, 0);
            free(as[i]);
        }
        free(as);
        if (st) {
            fail_quietly(2);
        }
        return substs != ran ? last_status : 0;
    }
    builtin_fn fn = nullptr;
    int kind = builtin_kind(f.v[0], &fn);
    struct func *fun = kind == B_SPECIAL ? nullptr : func_find(f.v[0]);
    if (kind == B_SPECIAL || fun || kind == B_REGULAR) {
        struct restore_var *rv =
            xmalloc((size_t)(n->nassigns + 1) * sizeof(*rv));
        for (int i = 0; i < n->nassigns; i++) {
            char *eq = strchr(as[i], '=');
            *eq = '\0';
            struct var *v = var_find(as[i], strlen(as[i]));
            rv[i] = (struct restore_var){
                xstrdup(as[i]), v && v->value ? xstrdup(v->value) : nullptr,
                v != nullptr, v ? v->flags : 0};
            var_set(as[i], eq + 1, kind == B_SPECIAL ? 0 : V_EXPORT);
        }
        struct saves sv = {0};
        jmp_buf jb, *outer = on_error;
        on_error = &jb;
        if (setjmp(jb) == 0) {
            redirect(n->redirs, &sv, kind == B_SPECIAL);
            st = fun ? run_function(fun, f.n, f.v) : fn(f.n, f.v);
            fflush(nullptr);
        } else {
            st = last_status ? last_status : 1;
        }
        on_error = outer;
        if (fn == b_exec && f.n == 1) {
            for (int k = 0; k < sv.n; k++) {
                if (sv.v[k].copy >= 0) {
                    close(sv.v[k].copy);
                }
            }
        } else {
            restore(&sv);
        }

        for (int i = 0; i < n->nassigns; i++) {
            if (kind != B_SPECIAL) {
                if (rv[i].had) {
                    var_set(rv[i].name, rv[i].value, 0);
                    struct var *v = var_find(rv[i].name, strlen(rv[i].name));
                    v->flags = rv[i].flags;
                } else {
                    var_unset(rv[i].name);
                }
            }
            free(rv[i].name), free(rv[i].value), free(as[i]);
        }
        free(rv), free(as);
        free_fields(&f);
        return st;
    }
    char **env = make_env(as, n->nassigns);
    if (nofork) {
        on_error = nullptr;
        redirect(n->redirs, nullptr, 0);
        exec_command(f.v, env);
    }
    struct job *j = job_new(describe(n));
    if (fork_child(j, 1) == 0) {
        redirect(n->redirs, nullptr, 0);
        exec_command(f.v, env);
    }
    for (char **e = env + n->nassigns; *e; e++) {
        free(*e);
    }
    free(env);
    for (int i = 0; i < n->nassigns; i++) {
        free(as[i]);
    }
    free(as);
    free_fields(&f);
    return wait_job(j, 1);
}

static void move_fd(int from, int to) {
    if (from != to) {
        dup2(from, to);
        close(from);
    }
}

static int run_pipe(struct node *n) {
    struct job *j = job_new(describe(n));
    int in = -1;
    for (int i = 0; i < n->ncmds; i++) {
        int p[2] = {-1, -1};
        if (i + 1 < n->ncmds && pipe(p) != 0) {
            fail("pipe: %s", strerror(errno));
        }
        if (fork_child(j, 1) == 0) {
            if (in >= 0) {
                move_fd(in, STDIN_FILENO);
            }
            if (p[1] >= 0) {
                close(p[0]);
                move_fd(p[1], STDOUT_FILENO);
            }
            _exit(run(n->cmds[i], 1));
        }
        if (in >= 0) {
            close(in);
        }
        if (p[1] >= 0) {
            close(p[1]);
        }
        in = p[0];
    }
    int st = wait_job(j, 1);
    return n->bang ? !st : st;
}

static int with_redirs(struct node *n, int (*body)(struct node *)) {
    if (!n->redirs) {
        return body(n);
    }
    struct saves sv = {0};
    jmp_buf jb, *outer = on_error;
    on_error = &jb;
    int st;
    if (setjmp(jb) == 0) {
        redirect(n->redirs, &sv, 0);
        st = body(n);
    } else {
        st = 1;
    }
    on_error = outer;
    restore(&sv);
    return st;
}

static int cond(struct node *n) {
    in_condition++;
    int st = run(n, 0);
    in_condition--;
    return st;
}

static int loop_exit(void) {
    if (returning) {
        return 1;
    }
    if (breaking) {
        breaking--;
        return 1;
    }
    if (continuing) {
        if (--continuing) {
            return 1;
        }
    }
    return 0;
}

static int body_group(struct node *n) { return run(n->a, 0); }

static int body_if(struct node *n) {
    if (cond(n->a) == 0) {
        return run(n->b, 0);
    }
    return n->c ? run(n->c, 0) : 0;
}

static int body_loop(struct node *n) {
    int st = 0;
    loop_depth++;
    for (;;) {
        int c = cond(n->a);
        if (breaking || returning || continuing) {
            if (loop_exit()) {
                break;
            }
            continue;
        }
        if ((c == 0) != (n->type == N_WHILE)) {
            break;
        }
        st = run(n->b, 0);
        if (loop_exit()) {
            break;
        }
    }
    loop_depth--;
    return st;
}

static int body_for(struct node *n) {
    struct fields f = {0};
    if (n->has_in) {
        for (int i = 0; i < n->nwords; i++) {
            expand_fields(n->words[i], &f);
        }
    } else {
        for (int i = 0; i < nparams; i++) {
            add_field(&f, xstrdup(params[i]));
        }
    }
    int st = 0;
    loop_depth++;
    for (int i = 0; i < f.n; i++) {
        if (var_set(n->name, f.v[i], 0)) {
            st = 1;
            break;
        }
        st = run(n->a, 0);
        if (loop_exit()) {
            break;
        }
    }
    loop_depth--;
    free_fields(&f);
    return st;
}

static int body_case(struct node *n) {
    char *w = expand_str(n->name, 0);
    int st = 0;
    for (struct case_item *it = n->items; it; it = it->next) {
        for (int k = 0; k < it->npats; k++) {
            char *pat = expand_pattern(it->pats[k]);
            int hit = fnmatch(pat, w, 0) == 0;
            free(pat);
            if (hit) {
                st = it->body ? run(it->body, 0) : 0;
                free(w);
                return st;
            }
        }
    }
    free(w);
    return st;
}

static int run_subshell(struct node *n, int nofork) {
    if (nofork) {
        on_error = nullptr;
        redirect(n->redirs, nullptr, 0);
        sh_exit(run(n->a, 0));
    }
    struct job *j = job_new(describe(n));
    if (fork_child(j, 1) == 0) {
        redirect(n->redirs, nullptr, 0);
        sh_exit(run(n->a, 0));
    }
    return wait_job(j, 1);
}

static int run_bg(struct node *n) {
    struct job *j = job_new(describe(n->a));
    int jc = job_control;
    pid_t pid = fork_child(j, 0);
    if (pid == 0) {
        if (!jc) {
            signal(SIGINT, SIG_IGN);
            signal(SIGQUIT, SIG_IGN);
            int null = open("/dev/null", O_RDONLY);
            if (null >= 0) {
                dup2(null, STDIN_FILENO);
                close(null);
            }
        }
        sh_exit(run(n->a, 1));
    }
    last_bg = pid;
    if (interactive) {
        fprintf(stderr, "[%d] %d\n", (int)(j - jobs) + 1, (int)pid);
    }
    return 0;
}

static int run(struct node *n, int nofork) {
    if (!n) {
        return 0;
    }
    int st = 0;
    switch (n->type) {
    case N_SEQ:
        run(n->a, 0);
        if (breaking || continuing || returning || exiting) {
            return last_status;
        }
        st = run(n->b, nofork);
        break;
    case N_AND:
    case N_OR: {
        int a = cond(n->a);
        last_status = a;
        if (breaking || continuing || returning) {
            return a;
        }
        st = (a == 0) == (n->type == N_AND) ? run(n->b, nofork) : a;
        last_status = st;
        return st;
    }
    case N_BG:
        st = run_bg(n);
        break;
    case N_SIMPLE:
        st = run_simple(n, nofork);
        break;
    case N_PIPE:
        st = run_pipe(n);
        if (n->bang) {
            last_status = st;
            return st;
        }
        break;
    case N_SUBSHELL:
        st = run_subshell(n, nofork);
        break;
    case N_GROUP:
        st = with_redirs(n, body_group);
        break;
    case N_IF:
        st = with_redirs(n, body_if);
        break;
    case N_WHILE:
    case N_UNTIL:
        st = with_redirs(n, body_loop);
        break;
    case N_FOR:
        st = with_redirs(n, body_for);
        break;
    case N_CASE:
        st = with_redirs(n, body_case);
        break;
    case N_FUNC: {
        struct func *f = func_find(n->name);
        if (!f) {
            f = xmalloc(sizeof(*f));
            f->name = xstrdup(n->name);
            f->next = funcs;
            funcs = f;
        }
        f->body = n->a;
        f->arena = arena;
        arena->keep = 1;
        st = 0;
        break;
    }
    }
    last_status = st;
    run_traps();
    if (opt_e && st && !in_condition && !breaking && !continuing &&
        !returning && n->type != N_SEQ) {
        sh_exit(st);
    }
    return st;
}

/*
 * reading and executing
 */

static char *prompt_text(int which) {
    const char *ps = var_get(which == PS1 ? "PS1" : "PS2");
    char *p = nullptr;
    if (!ps) {
        return nullptr;
    }
    jmp_buf jb, *outer = on_error;
    on_error = &jb;
    if (setjmp(jb) == 0) {
        p = expand_str(ps, X_HERE);
    }
    on_error = outer;
    return p;
}

static void print_prompt(int which) {
    char *p = prompt_text(which);
    if (p) {
        fputs(p, stderr);
        free(p);
    }
    fflush(stderr);
}

static int run_source(struct src *src) {
    int st = 0;
    for (;;) {
        struct arena *a = arena_new(), *outer_arena = arena;
        arena = a;
        jmp_buf jb, *outer = on_error;
        on_error = &jb;
        struct parser p = {.src = src};
        int done = 0;
        if (setjmp(jb) == 0) {
            if (src->prompt) {
                reap(1);
                src->prompt = PS1;
            }
            if (peek(&p)->t == T_NEWLINE) {
                take(&p);
                hist_commit(0);
            } else if (peek(&p)->t == T_EOF) {
                done = 1;
            } else {
                struct node *n = parse_list(&p, 1);
                struct token t = take(&p);
                if (t.t != T_NEWLINE && t.t != T_EOF) {
                    syntax(&p, t.t == T_RPAREN ? "unexpected )"
                               : t.t == T_WORD ? "unexpected word"
                                               : "unexpected operator");
                }
                done = t.t == T_EOF;
                if (src->prompt) {
                    hist_commit(n && n->type == N_FUNC);
                }
                if (n && !opt_n) {
                    st = run(n, 0);
                }
            }
        } else {
            st = last_status;
            if (interactive && src->prompt && !src->line_start) {

                int c;
                while ((c = src_getc(src)) != EOF && c != '\n') {
                }
            }
            if (src->prompt) {
                hist_commit(0);
            }
            got_sigint = 0;
        }
        on_error = outer;
        arena = outer_arena;
        if (!a->keep) {
            arena_free(a);
        }
        if (done || src->eof || exiting || returning) {
            break;
        }
    }
    return st;
}

static int run_string(const char *text, const char *name) {
    (void)name;
    struct src s = {.str = text, .fd = -1, .line_start = 1};
    return run_source(&s);
}

static char *cmd_subst(const char *text) {
    int p[2];
    if (pipe(p) != 0) {
        fail("pipe: %s", strerror(errno));
    }
    fflush(nullptr);
    pid_t pid = fork();
    if (pid < 0) {
        fail("fork: %s", strerror(errno));
    }
    if (pid == 0) {
        close(p[0]);
        move_fd(p[1], STDOUT_FILENO);
        in_child = 1;
        job_control = 0;
        interactive = 0;
        on_error = nullptr;
        child_signals();
        sh_exit(run_string(text, "$(...)"));
    }
    close(p[1]);
    struct str out = {0};
    sadd(&out, "", 0);
    char buf[512];
    ssize_t n;
    while ((n = read(p[0], buf, sizeof(buf))) != 0) {
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        sadd(&out, buf, (size_t)n);
    }
    close(p[0]);
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
    last_status = status_of(st);
    substs++;
    while (out.n && out.s[out.n - 1] == '\n') {
        out.s[--out.n] = '\0';
    }
    return out.s;
}

static const char *find_path(const char *name, char *buf) {
    const char *path = var_get("PATH");
    if (!path) {
        path = "/bin";
    }
    for (const char *p = path;;) {
        const char *e = strchr(p, ':');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        snprintf(buf, PATH_MAX, "%.*s%s%s", (int)len, p, len ? "/" : "", name);
        struct stat st;
        if (stat(buf, &st) == 0 && S_ISREG(st.st_mode) &&
            access(buf, X_OK) == 0) {
            return buf;
        }
        if (!e) {
            return nullptr;
        }
        p = e + 1;
    }
}
