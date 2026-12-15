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
    // from str
    if (s->str) {
        return s->str[s->pos] ? (unsigned char)s->str[s->pos++] : EOF;
    }

    // from vi_edit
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

    // operator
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

    // word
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

    // redirection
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
    N_SIMPLE,   // words, assigns, redirs
    N_PIPE,     // cmds, bang
    N_AND,      // a, b
    N_OR,       // a, b
    N_SEQ,      // a, b
    N_BG,       // a
    N_SUBSHELL, // a
    N_GROUP,    // a
    N_IF,       // a, b, c
    N_WHILE,    // a, b
    N_UNTIL,    // a, b
    N_FOR,      // name, words, a
    N_CASE,     // name, items
    N_FUNC,     // name, a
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
