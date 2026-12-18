#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <glob.h>
#undef glob
int glob(const char *pattern, int flags, int (*errfunc)(const char *, int),
         glob_t *g);

static const char *tilde(const char *p, char *buf, size_t size) {

    if (p[0] != '~') {
        return p;
    }

    const char *slash = strchr(p, '/'), *home = NULL;
    size_t n = slash ? (size_t)(slash - p - 1) : strlen(p + 1);
    if (n == 0) {
        home = getenv("HOME");

        if (!home) {
            struct passwd *pw = getpwuid(getuid());
            home = pw ? pw->pw_dir : NULL;
        }
    } else {
        char user[256];
        snprintf(user, sizeof user, "%.*s", (int)n, p + 1);
        struct passwd *pw = getpwnam(user);
        home = pw ? pw->pw_dir : NULL;
    }
    if (!home) {
        return p;
    }
    snprintf(buf, size, "%s%s", home, slash ? slash : "");
    return buf;
}

static int braces(const char *p, int flags, int (*errfunc)(const char *, int),
                  glob_t *g, int *any) {

    const char *open = strchr(p, '{');
    const char *close = open ? strchr(open, '}') : NULL;
    if (!open || !close) {
        int r = glob(p, flags | (*any ? GLOB_APPEND : 0), errfunc, g);
        *any |= r == 0 || r == GLOB_NOMATCH;
        return r;
    }

    int r = GLOB_NOMATCH;
    for (const char *a = open + 1; a <= close;) {
        const char *e = a;
        while (e < close && *e != ',') {
            e++;
        }
        char buf[PATH_MAX];
        snprintf(buf, sizeof buf, "%.*s%.*s%s", (int)(open - p), p,
                 (int)(e - a), a, close + 1);
        int one = braces(buf, flags, errfunc, g, any);
        if (one == 0 || (one != GLOB_NOMATCH && r == GLOB_NOMATCH)) {
            r = one;
        }
        a = e + 1;
    }
    return r;
}

int compat_glob(const char *pattern, int flags,
                int (*errfunc)(const char *, int), glob_t *g) {
    char buf[PATH_MAX];
    if (flags & GLOB_TILDE) {
        pattern = tilde(pattern, buf, sizeof buf);
    }
    int any = (flags & GLOB_APPEND) != 0,
        want = flags & ~(GLOB_TILDE | GLOB_BRACE | GLOB_APPEND);
    if (flags & GLOB_BRACE) {
        return braces(pattern, want, errfunc, g, &any);
    }
    return glob(pattern, want | (any ? GLOB_APPEND : 0), errfunc, g);
}
