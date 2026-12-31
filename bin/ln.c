#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "path.h"

static bool force, sym, follow;

// The directory that path is in: "a/b" is looked up as "a/.", and "b" as ".".
static bool stat_parent(const char *path, struct stat *st) {
    char dir[PATH_MAX];
    int len = get_last_part(path) - path;
    return snprintf(dir, sizeof(dir), "%.*s.", len, path) < PATH_MAX &&
           stat(dir, st) == 0;
}

// Are they the same name in the same directory? "a" and "./a" are.
static bool is_same_name(const char *a, const char *b) {
    struct stat a_dir, b_dir;
    return !strcmp(get_last_part(a), get_last_part(b)) &&
           stat_parent(a, &a_dir) && stat_parent(b, &b_dir) &&
           is_same_file(&a_dir, &b_dir);
}

static int make(const char *src, const char *dst) {
    // A hard link needs a source, not a directory; look before -f removes
    // anything
    struct stat s, d;
    bool has_src = !(sym || follow ? stat(src, &s) : lstat(src, &s));
    if (!sym && !has_src) {
        fprintf(stderr, "ln: %s: %s\n", src, strerror(errno));
        return 1;
    }
    if (!sym && S_ISDIR(s.st_mode)) {
        fprintf(stderr, "ln: %s: is a directory\n", src);
        return 1;
    }

    // -f: remove what is there, if it is not the source, and not a link to it
    // already
    if (force && !lstat(dst, &d)) {
        bool same = has_src && is_same_file(&s, &d);
        if ((same || !sym) && is_same_name(src, dst)) {
            fprintf(stderr, "ln: %s and %s are the same file\n", src, dst);
            return 1;
        }
        if (same && !sym) {
            return 0;
        }
        if (unlink(dst) != 0) {
            fprintf(stderr, "ln: %s: %s\n", dst, strerror(errno));
            return 1;
        }
    }

    // Create link
    int r = sym ? symlink(src, dst)
                : linkat(AT_FDCWD, src, AT_FDCWD, dst,
                         follow ? AT_SYMLINK_FOLLOW : 0);
    if (r != 0) {
        fprintf(stderr, "ln: %s: %s\n", dst, strerror(errno));
        return 1;
    }
    return 0;
}

static int into(const char *src, const char *dir) {
    char copy[PATH_MAX], path[PATH_MAX];
    const char *base = strrchr(src, '/');
    snprintf(copy, sizeof(copy), "%s", base ? base + 1 : src);
    if (snprintf(path, sizeof(path), "%s/%s", dir, copy) >= (int)sizeof(path)) {
        fprintf(stderr, "ln: %s/%s: %s\n", dir, copy, strerror(ENAMETOOLONG));
        return 1;
    }
    return make(src, path);
}

int main(int argc, char *argv[]) {
    // Parse arguments
    int c;
    while ((c = getopt(argc, argv, "fsLP")) != -1) {
        switch (c) {
        case 'f':
            force = true;
            break;
        case 's':
            sym = true;
            break;
        case 'L':
            follow = true;
            break;
        case 'P':
            follow = false;
            break;
        default:
            fprintf(stderr, "usage: ln [-fs] [-L|-P] source... target\n");
            return 2;
        }
    }
    int n = argc - optind;
    if (n < 1) {
        fprintf(stderr, "usage: ln [-fs] [-L|-P] source... target\n");
        return 2;
    }

    // Create links
    char **ops = argv + optind;
    const char *last = n > 1 ? ops[n - 1] : ".";
    struct stat st;
    bool is_dir = stat(last, &st) == 0 && S_ISDIR(st.st_mode);
    if (n == 2 && !is_dir) {
        return make(ops[0], ops[1]);
    }
    if (!is_dir) {
        fprintf(stderr, "ln: %s: %s\n", last, strerror(ENOTDIR));
        return 1;
    }
    int status = 0;
    for (int i = 0; i < (n > 1 ? n - 1 : 1); i++) {
        status |= into(ops[i], last);
    }
    return status;
}
