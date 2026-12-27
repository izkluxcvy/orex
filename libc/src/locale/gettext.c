#include <errno.h>
#include <fcntl.h>
#include <iconv.h>
#include <langinfo.h>
#include <libintl.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <arch.h>
#include <locale_impl.h>

static volatile int lock;

static void take() {
    while (__atomic_exchange_n(&lock, 1, __ATOMIC_ACQUIRE)) {
        __spin_pause();
    }
}

static void give() { __atomic_store_n(&lock, 0, __ATOMIC_RELEASE); }

struct binding {
    struct binding *next;
    char *domain, *dir, *codeset;
};

static struct binding *bindings;
static char *current = "messages";

struct catalog {
    struct catalog *next;
    char *path;
    char *codeset;
    const char *data;
    size_t size;
    int swap;
    uint32_t n, orig, trans;
    const char *plural;
    unsigned long nplurals;
    char **converted;
    uint32_t *conv_len;
    iconv_t cd;
};

static struct catalog *catalogs;

static uint32_t word(const struct catalog *c, uint32_t off) {
    uint32_t v;
    memcpy(&v, c->data + off, sizeof(v));
    return c->swap ? __builtin_bswap32(v) : v;
}

static const char *str(const struct catalog *c, uint32_t table, uint32_t i,
                       uint32_t *len) {
    uint64_t at = (uint64_t)table + 8ULL * i;
    if (at + 8 > c->size) {
        return nullptr;
    }
    uint32_t n = word(c, (uint32_t)at);
    uint32_t off = word(c, (uint32_t)at + 4);
    if ((uint64_t)off + n >= c->size || c->data[off + n]) {
        return nullptr;
    }
    *len = n;
    return c->data + off;
}

static void header(struct catalog *c, char **charset) {
    uint32_t len;
    const char *h = c->n ? str(c, c->orig, 0, &len) : nullptr;
    if (!h || *h || !(h = str(c, c->trans, 0, &len))) {
        return;
    }
    const char *p = strstr(h, "Plural-Forms:");
    if (p) {
        const char *np = strstr(p, "nplurals=");
        const char *ex = strstr(p, "plural=");
        while (ex && ex > p && ex[-1] == 'n') {
            ex = strstr(ex + 1, "plural=");
        }
        if (np && ex) {
            c->nplurals = strtoul(np + 9, nullptr, 10);
            c->plural = ex + 7;
        }
    }
    p = strstr(h, "charset=");
    if (p) {
        p += 8;
        size_t n = strcspn(p, " \t\n;");
        *charset = strndup(p, n);
    }
}

static struct catalog *load(const char *path, const char *want_codeset) {
    for (struct catalog *c = catalogs; c; c = c->next) {
        if (!strcmp(c->path, path) &&
            (!c->data || !strcmp(c->codeset ? c->codeset : "",
                                 want_codeset ? want_codeset : ""))) {
            return c;
        }
    }
    struct catalog *c = calloc(1, sizeof(*c));
    if (!c || !(c->path = strdup(path))) {
        free(c);
        return nullptr;
    }
    c->next = catalogs;
    catalogs = c;
    c->cd = (iconv_t)-1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) || st.st_size < 28) {
        if (fd >= 0) {
            close(fd);
        }
        return c;
    }
    char *buf = malloc((size_t)st.st_size);
    size_t got = 0;
    while (buf && got < (size_t)st.st_size) {
        ssize_t k = read(fd, buf + got, (size_t)st.st_size - got);
        if (k <= 0) {
            break;
        }
        got += (size_t)k;
    }
    close(fd);
    uint32_t magic;
    if (!buf || got != (size_t)st.st_size ||
        (memcpy(&magic, buf, sizeof(magic)), 0) ||
        (magic != 0x950412de && magic != 0xde120495)) {
        free(buf);
        return c;
    }

    c->data = buf;
    c->size = got;
    c->swap = magic == 0xde120495;
    c->n = word(c, 8);
    c->orig = word(c, 12);
    c->trans = word(c, 16);
    if ((uint64_t)c->orig + 8ULL * c->n > got ||
        (uint64_t)c->trans + 8ULL * c->n > got) {
        c->data = nullptr;
        free(buf);
        return c;
    }
    char *charset = nullptr;
    header(c, &charset);
    c->codeset = strdup(want_codeset ? want_codeset : "");
    if (want_codeset && charset && strcasecmp(charset, want_codeset)) {
        c->cd = iconv_open(want_codeset, charset);
        if (c->cd != (iconv_t)-1) {
            c->converted = calloc(c->n, sizeof(*c->converted));
            c->conv_len = calloc(c->n, sizeof(*c->conv_len));
            if (!c->converted || !c->conv_len) {
                free(c->converted);
                free(c->conv_len);
                c->converted = nullptr;
                c->conv_len = nullptr;
            }
        }
    }
    free(charset);
    return c;
}

/*
 * Plural-Forms
 */

struct parser {
    const char *p;
    unsigned long n;
    bool bad;
};

static unsigned long cond(struct parser *ps);

static void ws(struct parser *ps) {
    while (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' ||
           *ps->p == '\r') {
        ps->p++;
    }
}

static unsigned long primary(struct parser *ps) {
    ws(ps);
    if (*ps->p == '(') {
        ps->p++;
        unsigned long v = cond(ps);
        ws(ps);
        if (*ps->p++ != ')') {
            ps->bad = true;
        }
        return v;
    }
    if (*ps->p == '!') {
        ps->p++;
        return !primary(ps);
    }
    if (*ps->p == 'n') {
        ps->p++;
        return ps->n;
    }
    if (*ps->p >= '0' && *ps->p <= '9') {
        char *e;
        unsigned long v = strtoul(ps->p, &e, 10);
        ps->p = e;
        return v;
    }
    ps->bad = true;
    return 0;
}

static const char *const ops[][4] = {
    {"||"},     {"&&"},          {"==", "!="}, {"<=", ">=", "<", ">"},
    {"+", "-"}, {"*", "/", "%"},
};
#define LEVELS (int)(sizeof(ops) / sizeof(ops[0]))

static int match(struct parser *ps, int level, const char **op) {
    ws(ps);
    for (int i = 0; i < 4 && ops[level][i]; i++) {
        size_t k = strlen(ops[level][i]);
        if (!strncmp(ps->p, ops[level][i], k)) {
            *op = ops[level][i];
            ps->p += k;
            return 1;
        }
    }
    return 0;
}

static unsigned long binary(struct parser *ps, int level) {
    if (level == LEVELS) {
        return primary(ps);
    }
    unsigned long v = binary(ps, level + 1);
    const char *op;
    while (match(ps, level, &op)) {
        unsigned long r = binary(ps, level + 1);
        switch (op[0]) {
        case '|':
            v = v || r;
            break;
        case '&':
            v = v && r;
            break;
        case '=':
            v = v == r;
            break;
        case '!':
            v = v != r;
            break;
        case '<':
            v = op[1] ? v <= r : v < r;
            break;
        case '>':
            v = op[1] ? v >= r : v > r;
            break;
        case '+':
            v += r;
            break;
        case '-':
            v -= r;
            break;
        case '*':
            v *= r;
            break;
        case '/':
            v = r ? v / r : (ps->bad = true, 0);
            break;
        case '%':
            v = r ? v % r : (ps->bad = true, 0);
            break;
        }
    }
    return v;
}

static unsigned long cond(struct parser *ps) {
    unsigned long c = binary(ps, 0);
    ws(ps);
    if (*ps->p != '?') {
        return c;
    }
    ps->p++;
    unsigned long a = cond(ps);
    ws(ps);
    if (*ps->p++ != ':') {
        ps->bad = true;
    }
    unsigned long b = cond(ps);
    return c ? a : b;
}

static unsigned long plural_index(const struct catalog *c, unsigned long n) {
    if (!c->plural) {
        return n != 1;
    }
    struct parser ps = {c->plural, n, false};
    unsigned long i = cond(&ps);
    return ps.bad || i >= c->nplurals ? 0 : i;
}

/*
 * lookup
 */

static const char *find(struct catalog *c, const char *msgid, int plural,
                        unsigned long n) {
    uint32_t lo = 0, hi = c->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        uint32_t len;
        const char *o = str(c, c->orig, mid, &len);
        if (!o) {
            return nullptr;
        }
        int d = strcmp(msgid, o);
        if (d > 0) {
            lo = mid + 1;
        } else if (d < 0) {
            hi = mid;
        } else {
            uint32_t tlen;
            const char *t = str(c, c->trans, mid, &tlen);
            if (!t) {
                return nullptr;
            }
            if (c->converted) {
                if (!c->converted[mid]) {
                    size_t outsz = 4 * (size_t)tlen + 16;
                    char *out = malloc(outsz);
                    char *op = out;
                    char *ip = (char *)t;
                    size_t il = tlen + 1;
                    size_t ol = outsz;
                    iconv(c->cd, nullptr, nullptr, nullptr, nullptr);
                    if (!out ||
                        iconv(c->cd, &ip, &il, &op, &ol) == (size_t)-1) {
                        free(out);
                        out = nullptr;
                    }
                    c->converted[mid] = out;
                    c->conv_len[mid] = out ? (uint32_t)(op - out - 1) : 0;
                }
                if (c->converted[mid]) {
                    t = c->converted[mid];
                    tlen = c->conv_len[mid];
                }
            }
            if (plural) {
                const char *end = t + tlen;
                for (unsigned long i = plural_index(c, n); i && t < end; i--) {
                    t += strlen(t) + 1;
                }
                if (t >= end && tlen) {
                    return nullptr;
                }
            }
            return t;
        }
    }
    return nullptr;
}

static const char *category_dir(int cat) {
    static const char *const d[] = {"LC_CTYPE",   "LC_NUMERIC",  "LC_TIME",
                                    "LC_COLLATE", "LC_MONETARY", "LC_MESSAGES"};
    return cat >= 0 && cat < LC_ALL ? d[cat] : nullptr;
}

static const char *try_locale(const char *dir, const char *name, size_t nlen,
                              const char *catd, const char *domain,
                              const char *codeset, const char *msgid,
                              int plural, unsigned long n) {
    char loc[LOCALE_NAME_MAX + 32];
    size_t cuts[4], k = 0;
    if (nlen >= sizeof(loc)) {
        return nullptr;
    }
    memcpy(loc, name, nlen);
    loc[nlen] = 0;
    cuts[k++] = nlen;
    char *at = strchr(loc, '@');
    char *dot = strchr(loc, '.');
    char *us = strchr(loc, '_');
    if (at) {
        cuts[k++] = (size_t)(at - loc);
    }
    if (dot) {
        cuts[k++] = (size_t)(dot - loc);
    }
    if (us) {
        cuts[k++] = (size_t)(us - loc);
    }
    for (size_t i = 0; i < k; i++) {
        char path[PATH_MAX];
        if ((size_t)snprintf(path, sizeof(path), "%s/%.*s/%s/%s.mo", dir,
                             (int)cuts[i], loc, catd, domain) >= sizeof(path)) {
            continue;
        }
        struct catalog *c = load(path, codeset);
        if (c && c->data) {
            const char *t = find(c, msgid, plural, n);
            if (t) {
                return t;
            }
        }
    }
    return nullptr;
}

char *dcngettext_l(const char *domain, const char *msgid, const char *plural_id,
                   unsigned long n, int cat, locale_t loc) {
    const char *fallback = plural_id && n != 1 ? plural_id : msgid;
    const char *catd = category_dir(cat);
    if (!msgid || !catd) {
        return (char *)fallback;
    }
    int saved = errno;
    locale_t l = __real_locale(loc);
    const char *name = l->name[cat];
    if (__locale_kind(name) == 1) {
        return (char *)fallback;
    }
    take();
    if (!domain) {
        domain = current;
    }
    const char *dir = "/usr/share/locale";
    const char *codeset = nullptr;
    for (struct binding *b = bindings; b; b = b->next) {
        if (!strcmp(b->domain, domain)) {
            dir = b->dir ? b->dir : dir;
            codeset = b->codeset;
        }
    }
    if (!codeset) {
        codeset = nl_langinfo_l(CODESET, l);
    }
    const char *t = nullptr;
    const char *lang = getenv("LANGUAGE");
    for (const char *p = lang ? lang : ""; *p && !t;) {
        size_t k = strcspn(p, ":");
        if (k) {
            t = try_locale(dir, p, k, catd, domain, codeset, msgid, !!plural_id,
                           n);
        }
        p += k + (p[k] == ':');
    }
    if (!t) {
        t = try_locale(dir, name, strlen(name), catd, domain, codeset, msgid,
                       !!plural_id, n);
    }
    give();
    errno = saved;
    return (char *)(t ? t : fallback);
}

char *dcngettext(const char *domain, const char *msgid, const char *plural,
                 unsigned long n, int cat) {
    return dcngettext_l(domain, msgid, plural, n, cat, __cur_locale());
}

char *dngettext_l(const char *d, const char *m, const char *p, unsigned long n,
                  locale_t l) {
    return dcngettext_l(d, m, p, n, LC_MESSAGES, l);
}

char *ngettext_l(const char *m, const char *p, unsigned long n, locale_t l) {
    return dcngettext_l(NULL, m, p, n, LC_MESSAGES, l);
}

char *dcgettext_l(const char *d, const char *m, int cat, locale_t l) {
    return dcngettext_l(d, m, NULL, 1, cat, l);
}

char *dgettext_l(const char *d, const char *m, locale_t l) {
    return dcngettext_l(d, m, NULL, 1, LC_MESSAGES, l);
}

char *gettext_l(const char *m, locale_t l) {
    return dcngettext_l(NULL, m, NULL, 1, LC_MESSAGES, l);
}

char *dngettext(const char *d, const char *m, const char *p, unsigned long n) {
    return dcngettext(d, m, p, n, LC_MESSAGES);
}

char *ngettext(const char *m, const char *p, unsigned long n) {
    return dcngettext(NULL, m, p, n, LC_MESSAGES);
}

char *dcgettext(const char *d, const char *m, int cat) {
    return dcngettext(d, m, NULL, 1, cat);
}
char *dgettext(const char *d, const char *m) {
    return dcngettext(d, m, NULL, 1, LC_MESSAGES);
}
char *gettext(const char *m) {
    return dcngettext(NULL, m, NULL, 1, LC_MESSAGES);
}

char *textdomain(const char *domain) {
    if (!domain) {
        return current;
    }
    if (strlen(domain) >= TEXTDOMAIN_MAX) {
        errno = EINVAL;
        return nullptr;
    }
    char *d = *domain ? strdup(domain) : "messages";
    if (!d) {
        return nullptr;
    }
    take();
    current = d;
    give();
    return d;
}

static char *bind(const char *domain, const char *value, int which) {
    if (!domain || !*domain) {
        errno = EINVAL;
        return nullptr;
    }
    take();
    struct binding *b = bindings;
    while (b && strcmp(b->domain, domain)) {
        b = b->next;
    }
    if (!b && value) {
        b = calloc(1, sizeof(*b));
        if (!b || !(b->domain = strdup(domain))) {
            free(b);
            give();
            return nullptr;
        }
        b->next = bindings;
        bindings = b;
    }
    char *r = nullptr;
    if (b) {
        char **slot = which ? &b->codeset : &b->dir;
        if (value) {
            char *v = strdup(value);
            if (v) {
                *slot = v;
            }
        }
        r = *slot;
    }
    give();
    return r ? r : which ? nullptr : "/usr/share/locale";
}

char *bindtextdomain(const char *domain, const char *dir) {
    return bind(domain, dir, 0);
}

char *bind_textdomain_codeset(const char *domain, const char *codeset) {
    return bind(domain, codeset, 1);
}
