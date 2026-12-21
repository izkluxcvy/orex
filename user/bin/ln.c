#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool force, sym, follow;

static int make(const char *src, const char *dst) {
    // -f: not onto the same file
    struct stat s, d;
    if (force && !sym && !lstat(dst, &d) &&
        !(follow ? stat(src, &s) : lstat(src, &s)) && s.st_dev == d.st_dev &&
        s.st_ino == d.st_ino) {
        fprintf(stderr, "ln: %s and %s are the same file\n", src, dst);
        return 1;
    }

    // -f: remove existing file
    if (force && unlink(dst) != 0 && errno != ENOENT) {
        fprintf(stderr, "ln: %s: %s\n", dst, strerror(errno));
        return 1;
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
