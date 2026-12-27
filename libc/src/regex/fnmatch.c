#include <fnmatch.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

static size_t next(const char *s, wint_t *c) {
    if ((unsigned char)*s < 0x80) {
        *c = (unsigned char)*s;
        return 1;
    }

    mbstate_t st = {0};
    wchar_t wc;
    size_t k = mbrtowc(&wc, s, strlen(s), &st);
    if (k == (size_t)-1 || k == (size_t)-2 || !k) {
        *c = 0xdc00 + (unsigned char)*s;
        return 1;
    }
    *c = (wint_t)wc;
    return k;
}

static int same(wint_t a, wint_t b, int flags) {
    return a == b || ((flags & FNM_CASEFOLD) && towlower(a) == towlower(b));
}

static int bracket(const char *p, wint_t c, int flags, const char **end) {
    const char *s = p + 1;
    int neg = *s == '!' || *s == '^';
    int hit = 0;
    s += neg;
    for (int first = 1; *s && (first || *s != ']'); first = 0) {
        wint_t lo;
        // [[:class:]]
        if (*s == '[' && s[1] == ':') {
            const char *close = strstr(s + 2, ":]");
            char name[16];
            if (!close || (size_t)(close - s - 2) >= sizeof(name)) {
                return -1;
            }
            memcpy(name, s + 2, (size_t)(close - s - 2));
            name[close - s - 2] = '\0';
            wctype_t t = wctype(name);
            if (!t) {
                return -1;
            }
            hit |= iswctype(c, t) ||
                   ((flags & FNM_CASEFOLD) &&
                    (iswctype(towlower(c), t) || iswctype(towupper(c), t)));
            s = close + 2;
            continue;
        }

        if (*s == '[' && (s[1] == '=' || s[1] == '.')) {
            // [[e=]] or [[.c.]]
            char kind = s[1];
            const char *e = s + 2 + next(s + 2, &lo);
            if (e[0] != kind || e[1] != ']') {
                return -1;
            }
            s = e + 2;
            if (kind == '=') {
                hit |= same(c, lo, flags);
                continue;
            }
        } else {
            // [c]
            if (*s == '\\' && !(flags & FNM_NOESCAPE) && s[1]) {
                s++;
            }
            s += next(s, &lo);
        }

        if (*s == '-' && s[1] && s[1] != ']') {
            // [c-c]
            s++;
            wint_t hi;
            if (*s == '[' && s[1] == '.') {
                const char *e = s + 2 + next(s + 2, &hi);
                if (e[0] != '.' || e[1] != ']') {
                    return -1;
                }
                s = e + 2;
            } else {
                if (*s == '\\' && !(flags & FNM_NOESCAPE) && s[1]) {
                    s++;
                }
                s += next(s, &hi);
            }
            hit |= (c >= lo && c <= hi) ||
                   ((flags & FNM_CASEFOLD) &&
                    ((towlower(c) >= lo && towlower(c) <= hi) ||
                     (towupper(c) >= lo && towupper(c) <= hi)));
        } else {
            // [c]
            hit |= same(c, lo, flags);
        }
    }
    if (*s != ']') {
        return -1;
    }
    *end = s + 1;
    return hit != neg;
}

static int leading_dot(const char *s, const char *start, int flags) {
    return *s == '.' && (flags & FNM_PERIOD) &&
           (s == start || ((flags & FNM_PATHNAME) && s[-1] == '/'));
}

int fnmatch(const char *pattern, const char *string, int flags) {
    const char *p = pattern;
    const char *s = string;
    const char *star_p = nullptr, *star_s = nullptr;
    while (1) {
        if (*p == '*') {
            while (*p == '*') {
                p++;
            }
            if (leading_dot(s, string, flags)) {
                goto fail;
            }
            star_p = p;
            star_s = s;
            continue;
        }
        if (!*p) {
            if (!*s) {
                return 0;
            }
            goto fail;
        }
        if (!*s) {
            return FNM_NOMATCH;
        }

        wint_t c;
        size_t k = next(s, &c);
        const char *rest = nullptr;
        int ok;
        if (*p == '?') {
            ok = !((flags & FNM_PATHNAME) && c == '/') &&
                 !leading_dot(s, string, flags);
            rest = p + 1;
        } else if (*p == '[' && (ok = bracket(p, c, flags, &rest)) >= 0) {
            ok = ok && !((flags & FNM_PATHNAME) && c == '/') &&
                 !leading_dot(s, string, flags);
        } else {
            const char *q = p;
            if (*q == '\\' && !(flags & FNM_NOESCAPE) && q[1]) {
                q++;
            }
            wint_t pc;
            rest = q + next(q, &pc);
            ok = same(c, pc, flags);
        }
        if (ok) {
            p = rest;
            s += k;
            continue;
        }

    fail:
        if (!star_p || !*star_s || ((flags & FNM_PATHNAME) && *star_s == '/')) {
            return FNM_NOMATCH;
        }
        wint_t c2;
        star_s += next(star_s, &c2);
        p = star_p, s = star_s;
    }
}
