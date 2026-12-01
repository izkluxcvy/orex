#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

struct ctx {
    int (*fn)(const char *, const struct stat *, int, struct FTW *);
    int flags;
    dev_t dev;
    int cwd;
    char path[PATH_MAX];
};

static int report(struct ctx *c, const struct stat *st, int type,
                  struct FTW *f) {
    if (c->flags & FTW_CHDIR) {
        char save = c->path[f->base];
        c->path[f->base] = '\0';
        int r = fchdir(c->cwd) != 0 || (f->base && chdir(c->path) != 0);
        c->path[f->base] = save;
        if (r) {
            return -1;
        }
    }
    return c->fn(c->path, st, type, f);
}

static int visit(struct ctx *c, size_t len, int base, int level) {
    struct stat st;
    int type;
    int r = (c->flags & FTW_PHYS) ? lstat(c->path, &st) : stat(c->path, &st);
    if (r != 0) {
        if (!(c->flags & FTW_PHYS) && errno == ENOENT &&
            lstat(c->path, &st) == 0) {
            type = FTW_SLN;
        } else if (errno == EACCES || errno == ENOENT) {
            type = FTW_NS;
        } else {
            return -1;
        }
    } else if (S_ISDIR(st.st_mode)) {
        type = FTW_D;
    } else if (S_ISLNK(st.st_mode)) {
        type = FTW_SL;
    } else {
        type = FTW_F;
    }
    if ((c->flags & FTW_MOUNT) && level > 0 && type == FTW_D &&
        st.st_dev != c->dev) {
        return 0;
    }
    struct FTW f = {base, level};
    // file
    if (type != FTW_D) {
        return report(c, &st, type, &f);
    }

    // directory
    DIR *d = opendir(c->path);
    if (!d) {
        return report(c, &st, FTW_DNR, &f);
    }
    if (!(c->flags & FTW_DEPTH) && (r = report(c, &st, FTW_D, &f)) != 0) {
        closedir(d);
        return r;
    }
    r = 0;
    for (struct dirent *e; !r && (e = readdir(d));) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) {
            continue;
        }
        size_t n = strlen(e->d_name);
        size_t k = len && c->path[len - 1] != '/' ? len + 1 : len;
        if (k + n > PATH_MAX) {
            errno = ENAMETOOLONG;
            r = -1;
            break;
        }
        c->path[k - 1 + (k == len)] = '/';
        memcpy(c->path + k, e->d_name, n + 1);
        r = visit(c, k + n, (int)k, level + 1);
        c->path[len] = '\0';
    }
    closedir(d);
    if (!r && (c->flags & FTW_DEPTH)) {
        r = report(c, &st, FTW_DP, &f);
    }
    return r;
}

int nftw(const char *path,
         int (*fn)(const char *, const struct stat *, int, struct FTW *),
         int nfd, int flags) {
    (void)nfd;
    struct ctx *c = malloc(sizeof(*c));
    if (!c) {
        return -1;
    }
    size_t len = strlen(path);
    if (len >= PATH_MAX) {
        free(c);
        errno = ENAMETOOLONG;
        return -1;
    }
    c->fn = fn;
    c->flags = flags;
    memcpy(c->path, path, len + 1);
    struct stat st;
    c->dev = stat(path, &st) == 0 ? st.st_dev : 0;
    int base = 0;
    for (size_t i = 0; i + 1 < len; i++) {
        if (path[i] == '/') {
            base = (int)(i + 1);
        }
    }
    c->cwd = (flags & FTW_CHDIR) ? open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC)
                                 : -1;
    if ((flags & FTW_CHDIR) && c->cwd < 0) {
        free(c);
        return -1;
    }
    int r = visit(c, len, base, 0);
    if (c->cwd >= 0) {
        fchdir(c->cwd);
        close(c->cwd);
    }
    free(c);
    return r;
}

static int (*ftw_fn)(const char *, const struct stat *, int);

static int adapt(const char *p, const struct stat *st, int type,
                 struct FTW *f) {
    (void)f;
    return ftw_fn(p, st, type == FTW_SLN ? FTW_NS : type);
}

int ftw(const char *path, int (*fn)(const char *, const struct stat *, int),
        int nfd) {
    int (*saved)(const char *, const struct stat *, int) = ftw_fn;
    ftw_fn = fn;
    int r = nftw(path, adapt, nfd, 0);
    ftw_fn = saved;
    return r;
}
