#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <glob.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct found {
    char **v;
    size_t n, cap;
};

static int keep(struct found *f, const char *path, size_t len, int slash) {
    if (f->n == f->cap) {
        size_t cap = f->cap ? f->cap * 2 : 16;
        char **v = realloc(f->v, cap * sizeof(*v));
        if (!v) {
            return GLOB_NOSPACE;
        }
        f->v = v;
        f->cap = cap;
    }
    char *s = malloc(len + 2);
    if (!s) {
        return GLOB_NOSPACE;
    }
    memcpy(s, path, len);
    if (slash) {
        s[len++] = '/';
    }
    s[len] = '\0';
    f->v[f->n++] = s;
    return 0;
}

static int has_magic(const char *s, size_t n, int flags) {
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '*' || s[i] == '?' || s[i] == '[') {
            return 1;
        }
        if (s[i] == '\\' && !(flags & GLOB_NOESCAPE)) {
            i++;
        }
    }
    return 0;
}

static size_t unescape(char *dst, const char *s, size_t n, int flags) {
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\\' && !(flags & GLOB_NOESCAPE) && i + 1 < n) {
            i++;
        }
        dst[k++] = s[i];
    }
    return k;
}

struct ctx {
    int flags;
    int (*err)(const char *, int);
    struct found *out;
};

static int walk(struct ctx *c, char *path, size_t len, const char *pat) {
    while (*pat == '/') {
        if (len + 1 >= PATH_MAX) {
            return 0;
        }
        path[len++] = '/';
        pat++;
    }
    if (!*pat) {
        struct stat st;
        int dir = (c->flags & GLOB_MARK) && len && stat(path, &st) == 0 &&
                  S_ISDIR(st.st_mode) && path[len - 1] != '/';
        return keep(c->out, path, len, dir);
    }
    size_t n = strcspn(pat, "/");
    if (!has_magic(pat, n, c->flags)) {
        if (len + n >= PATH_MAX) {
            return 0;
        }
        len += unescape(path + len, pat, n, c->flags);
        path[len] = '\0';
        struct stat st;
        if (lstat(path, &st) != 0) {
            return 0;
        }
        return walk(c, path, len, pat + n);
    }

    // wildcard
    char comp[NAME_MAX + 1];
    if (n > NAME_MAX) {
        return 0;
    }
    memcpy(comp, pat, n);
    comp[n] = '\0';
    path[len] = '\0';
    DIR *d = opendir(len ? path : ".");
    if (!d) {
        if ((c->err && c->err(len ? path : ".", errno)) ||
            (c->flags & GLOB_ERR)) {
            return GLOB_ABORTED;
        }
        return 0;
    }
    int fl = FNM_PERIOD | ((c->flags & GLOB_NOESCAPE) ? FNM_NOESCAPE : 0);
    int r = 0;
    for (struct dirent *e; !r && (e = readdir(d));) {
        if (fnmatch(comp, e->d_name, fl) != 0) {
            continue;
        }
        size_t k = strlen(e->d_name);
        if (len + k >= PATH_MAX) {
            continue;
        }
        memcpy(path + len, e->d_name, k + 1);
        if (pat[n] == '/') {
            struct stat st;
            if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
                continue;
            }
        }
        r = walk(c, path, len + k, pat + n);
    }
    closedir(d);
    return r;
}

static int by_name(const void *a, const void *b) {
    return strcoll(*(char *const *)a, *(char *const *)b);
}

int glob(const char *__restrict pattern, int flags,
         int (*errfunc)(const char *, int), glob_t *__restrict g) {
    struct found f = {0};
    struct ctx c = {flags, errfunc, &f};
    char path[PATH_MAX];
    int r = walk(&c, path, 0, pattern);
    if (!r && !f.n && (flags & GLOB_NOCHECK)) {
        r = keep(&f, pattern, strlen(pattern), 0);
    }
    if (!r && !f.n) {
        free(f.v);
        return GLOB_NOMATCH;
    }
    if (r == GLOB_NOSPACE || r == GLOB_ABORTED) {
        for (size_t i = 0; i < f.n; i++) {
            free(f.v[i]);
        }
        free(f.v);
        return r;
    }
    if (!(flags & GLOB_NOSORT)) {
        qsort(f.v, f.n, sizeof(*f.v), by_name);
    }
    if (!(flags & (GLOB_DOOFFS | GLOB_APPEND))) {
        g->gl_offs = 0;
    }
    size_t offs = (flags & GLOB_DOOFFS) ? g->gl_offs : 0;
    size_t old = (flags & GLOB_APPEND) ? g->gl_pathc : 0;
    char **v = realloc((flags & GLOB_APPEND) ? g->gl_pathv : nullptr,
                       (offs + old + f.n + 1) * sizeof(*v));
    if (!v) {
        for (size_t i = 0; i < f.n; i++) {
            free(f.v[i]);
        }
        free(f.v);
        return GLOB_NOSPACE;
    }
    if (!(flags & GLOB_APPEND)) {
        for (size_t i = 0; i < offs; i++) {
            v[i] = nullptr;
        }
    }
    memcpy(v + offs + old, f.v, f.n * sizeof(*v));
    v[offs + old + f.n] = nullptr;
    free(f.v);
    g->gl_pathv = v;
    g->gl_pathc = old + f.n;
    return 0;
}

void globfree(glob_t *g) {
    size_t offs = g->gl_offs;
    for (size_t i = 0; g->gl_pathv && i < g->gl_pathc; i++) {
        free(g->gl_pathv[offs + i]);
    }
    free(g->gl_pathv);
    g->gl_pathv = nullptr;
    g->gl_pathc = 0;
}
