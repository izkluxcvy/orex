#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <nl_types.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "catalog.h"
#include "locale_impl.h"

struct __nl_cat {
    struct cat_entry *entries;
    uint32_t count;
    char *texts;
    size_t size;
};

static nl_catd load(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return NULL;
    }
    struct stat st;
    char *buf = NULL;
    if (fstat(fd, &st) || st.st_size < (off_t)sizeof(struct cat_header) ||
        !(buf = malloc((size_t)st.st_size))) {
        close(fd);
        free(buf);
        return NULL;
    }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t k = read(fd, buf + got, (size_t)st.st_size - got);
        if (k <= 0) {
            break;
        }
        got += (size_t)k;
    }
    close(fd);
    struct cat_header h;
    memcpy(&h, buf, sizeof h);
    size_t table = sizeof h + (size_t)h.count * sizeof(struct cat_entry);
    if (got != (size_t)st.st_size || memcmp(h.magic, CAT_MAGIC, 8) ||
        table > got) {
        free(buf);
        errno = EINVAL;
        return NULL;
    }
    nl_catd c = malloc(sizeof *c);
    if (!c) {
        free(buf);
        return NULL;
    }
    c->entries = (struct cat_entry *)(buf + sizeof h);
    c->count = h.count;
    c->texts = buf + table;
    c->size = got - table;
    for (uint32_t i = 0; i < c->count; i++) {
        struct cat_entry *e = &c->entries[i];
        if (e->off > c->size || e->len >= c->size - e->off ||
            c->texts[e->off + e->len]) {
            free(buf);
            free(c);
            errno = EINVAL;
            return NULL;
        }
    }
    return c;
}

static int expand(const char *t, size_t n, const char *name, const char *loc,
                  char *out) {
    const char *dot = strchr(loc, '.'), *us = strchr(loc, '_');
    size_t ll = strcspn(loc, "_.@");
    size_t k = 0;
#define ADD(p, len)                                                            \
    do {                                                                       \
        if (k + (len) >= PATH_MAX) {                                           \
            return -1;                                                         \
        }                                                                      \
        memcpy(out + k, p, len);                                               \
        k += len;                                                              \
    } while (0)
    for (size_t i = 0; i < n; i++) {
        if (t[i] != '%' || i + 1 == n) {
            ADD(&t[i], 1);
            continue;
        }
        switch (t[++i]) {
        case 'N':
            ADD(name, strlen(name));
            break;
        case 'L':
            ADD(loc, strlen(loc));
            break;
        case 'l':
            ADD(loc, ll);
            break;
        case 't':
            if (us) {
                ADD(us + 1, strcspn(us + 1, ".@"));
            }
            break;
        case 'c':
            if (dot) {
                ADD(dot + 1, strcspn(dot + 1, "@"));
            }
            break;
        case '%':
            ADD("%", 1);
            break;
        default:
            ADD(&t[i - 1], 2);
        }
    }
    out[k] = 0;
    return 0;
#undef ADD
}

nl_catd catopen(const char *name, int flag) {
    if (strchr(name, '/')) {
        nl_catd c = load(name);
        return c ? c : (nl_catd)-1;
    }
    const char *loc = flag == NL_CAT_LOCALE ? __cur_locale()->name[LC_MESSAGES]
                                            : getenv("LANG");
    if (!loc || !*loc) {
        loc = "C";
    }
    const char *path = getenv("NLSPATH");
    if (!path || !*path) {
        path =
            "/usr/share/locale/%L/%N:/usr/share/locale/%l/%N:/usr/share/nls/%N";
    }
    while (*path) {
        size_t n = strcspn(path, ":");
        char file[PATH_MAX];
        if (!expand(path, n, name, loc, file) && *file) {
            nl_catd c = load(file);
            if (c) {
                return c;
            }
        }
        path += n + (path[n] == ':');
    }
    errno = ENOENT;
    return (nl_catd)-1;
}

char *catgets(nl_catd c, int set, int msg, const char *s) {
    if (c == (nl_catd)-1 || !c) {
        errno = EBADF;
        return (char *)s;
    }
    uint32_t lo = 0, hi = c->count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        struct cat_entry *e = &c->entries[mid];
        if (e->set < (uint32_t)set ||
            (e->set == (uint32_t)set && e->msg < (uint32_t)msg)) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    if (lo < c->count && c->entries[lo].set == (uint32_t)set &&
        c->entries[lo].msg == (uint32_t)msg) {
        return c->texts + c->entries[lo].off;
    }
    errno = ENOMSG;
    return (char *)s;
}

int catclose(nl_catd c) {
    if (c == (nl_catd)-1 || !c) {
        errno = EBADF;
        return -1;
    }
    free((char *)c->entries - sizeof(struct cat_header));
    free(c);
    return 0;
}
