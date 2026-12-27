#include <errno.h>
#include <grp.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dbfile.h>

#define GROUP   "/etc/group"
#define MEM_MAX 64

static int parse(char *line, struct group *gr, char **mem) {
    char *f[4];
    char *end;
    if (__db_fields(line, f, 4) != 4) {
        return -1;
    }
    gr->gr_name = f[0];
    gr->gr_passwd = f[1];
    gr->gr_gid = (gid_t)strtoul(f[2], &end, 10);
    if (*end || !*f[2]) {
        return -1;
    }
    int n = 0;
    for (char *p = f[3]; *p && n < MEM_MAX;) {
        mem[n++] = p;
        p = strchr(p, ',');
        if (!p) {
            break;
        }
        *p++ = '\0';
    }
    mem[n] = nullptr;
    gr->gr_mem = mem;
    return 0;
}

static int copy_out(const struct group *src, struct group *gr, char *buf,
                    size_t size) {
    int n = 0;
    while (src->gr_mem[n]) {
        n++;
    }
    uintptr_t at =
        ((uintptr_t)buf + sizeof(char *) - 1) & ~(sizeof(char *) - 1);
    size_t pad = at - (uintptr_t)buf;
    size_t need = pad + (n + 1) * sizeof(char *);
    if (need > size) {
        return ERANGE;
    }
    char **mem = (char **)at;
    buf += need;
    size -= need;
    *gr = *src;
    if (!(gr->gr_name = __db_copy(src->gr_name, &buf, &size)) ||
        !(gr->gr_passwd = __db_copy(src->gr_passwd, &buf, &size))) {
        return ERANGE;
    }
    for (int i = 0; i < n; i++) {
        if (!(mem[i] = __db_copy(src->gr_mem[i], &buf, &size))) {
            return ERANGE;
        }
    }
    mem[n] = nullptr;
    gr->gr_mem = mem;
    return 0;
}

static int search(int (*match)(const struct group *, const void *),
                  const void *key, struct group *gr, char *buf, size_t size,
                  struct group **result) {
    *result = nullptr;
    int saved = errno;
    FILE *f = fopen(GROUP, "re");
    if (!f) {
        int err = errno == ENOENT ? 0 : errno;
        errno = saved;
        return err;
    }
    char *line = nullptr;
    char *mem[MEM_MAX + 1];
    size_t cap = 0;
    int err = 0;
    struct group tmp;
    while (__db_line(f, &line, &cap) == 0) {
        if (parse(line, &tmp, mem) == 0 && match(&tmp, key)) {
            if ((err = copy_out(&tmp, gr, buf, size)) == 0) {
                *result = gr;
            }
            break;
        }
    }
    free(line);
    fclose(f);
    errno = saved;
    return err;
}

static int by_name(const struct group *gr, const void *key) {
    return !strcmp(gr->gr_name, key);
}

static int by_gid(const struct group *gr, const void *key) {
    return gr->gr_gid == *(const gid_t *)key;
}

int getgrnam_r(const char *name, struct group *gr, char *buf, size_t size,
               struct group **result) {
    return search(by_name, name, gr, buf, size, result);
}

int getgrgid_r(gid_t gid, struct group *gr, char *buf, size_t size,
               struct group **result) {
    return search(by_gid, &gid, gr, buf, size, result);
}

static struct group *static_search(int (*match)(const struct group *,
                                                const void *),
                                   const void *key) {
    static struct group gr;
    static char *buf;
    static size_t size;
    struct group *result;
    while (1) {
        int err = search(match, key, &gr, buf, size, &result);
        if (err != ERANGE) {
            if (err) {
                errno = err;
            }
            return result;
        }
        size_t want = size ? 2 * size : 256;
        char *grow = realloc(buf, want);
        if (!grow) {
            return nullptr;
        }
        buf = grow;
        size = want;
    }
}

struct group *getgrnam(const char *name) {
    return static_search(by_name, name);
}

struct group *getgrgid(gid_t gid) { return static_search(by_gid, &gid); }

static FILE *ent;
static char *ent_line;
static size_t ent_cap;

void setgrent() {
    if (ent) {
        rewind(ent);
    }
}

void endgrent() {
    if (ent) {
        fclose(ent);
        ent = nullptr;
    }
}

struct group *getgrent() {
    static struct group gr;
    static char *mem[MEM_MAX + 1];
    if (!ent && !(ent = fopen(GROUP, "re"))) {
        return nullptr;
    }
    while (__db_line(ent, &ent_line, &ent_cap) == 0) {
        if (parse(ent_line, &gr, mem) == 0) {
            return &gr;
        }
    }
    return nullptr;
}

int getgrouplist(const char *user, gid_t group, gid_t *groups, int *ngroups) {
    int n = 0;
    int max = *ngroups;
    if (n < max) {
        groups[n] = group;
    }
    n++;
    FILE *f = fopen(GROUP, "re");
    char *line = nullptr;
    char *mem[MEM_MAX + 1];
    size_t cap = 0;
    struct group g;
    while (f && __db_line(f, &line, &cap) == 0) {
        if (parse(line, &g, mem) != 0 || g.gr_gid == group) {
            continue;
        }
        for (char **m = g.gr_mem; *m; m++) {
            if (!strcmp(*m, user)) {
                if (n < max) {
                    groups[n] = g.gr_gid;
                }
                n++;
                break;
            }
        }
    }
    free(line);
    if (f) {
        fclose(f);
    }
    *ngroups = n;
    return n > max ? -1 : 0;
}

int initgroups(const char *user, gid_t group) {
    gid_t list[NGROUPS_MAX];
    int n = NGROUPS_MAX;
    getgrouplist(user, group, list, &n);
    return setgroups((size_t)(n < NGROUPS_MAX ? n : NGROUPS_MAX), list);
}
