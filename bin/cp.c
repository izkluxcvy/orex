#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool force, interactive, preserve, rec;
static int status;
static int follow = 0; // 'H', 'L', 'P', or 0

static bool yes() {
    int c = getchar();
    int first = c;
    while (c != '\n' && c != EOF) {
        c = getchar();
    }
    return first == 'y' || first == 'Y';
}

static void keep_attrs(const char *dst, const struct stat *st, bool is_link) {
    // Copy times
    struct timespec ts[2] = {st->st_atim, st->st_mtim};
    int flag = is_link ? AT_SYMLINK_NOFOLLOW : 0;
    if (utimensat(AT_FDCWD, dst, ts, flag)) {
        warn("%s", dst);
        status = 1;
    }

    // Copy ownership
    mode_t mode = st->st_mode & 0777;
    if (fchownat(AT_FDCWD, dst, st->st_uid, st->st_gid, flag)) {
        mode &= ~(mode_t)(S_ISUID | S_ISGID);
        if (errno != EPERM) {
            warn("%s", dst);
            status = 1;
        }
    }

    // Copy mode
    if (!is_link && chmod(dst, mode)) {
        warn("%s", dst);
        status = 1;
    }
}

static int copy_data(int in, const char *src, int out, const char *dst) {
    // Read buffer
    char buf[65536];
    ssize_t n;
    while ((n = read(in, buf, sizeof(buf))) != 0) {
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            warn("%s", src);
            return -1;
        }

        // Write buffer
        for (ssize_t done = 0; done < n;) {
            ssize_t w = write(out, buf + done, (size_t)(n - done));
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                warn("%s", dst);
                return -1;
            }
            done += w;
        }
    }
    return 0;
}

static void copy_file(const char *src, const char *dst, const struct stat *st) {
    // Check if the same file
    struct stat dt;
    struct stat to = *st;
    bool exists = !stat(dst, &dt);
    if (S_ISLNK(st->st_mode)) {
        stat(src, &to);
    }
    if (exists && dt.st_dev == to.st_dev && dt.st_ino == to.st_ino) {
        warnx("%s and %s are the same file", src, dst);
        status = 1;
        return;
    }

    // -i: ask
    if (exists && interactive) {
        fprintf(stderr, "cp: overwrite %s? ", dst);
        if (!yes()) {
            return;
        }
    }

    // Symbolic link
    if (S_ISLNK(st->st_mode)) {
        char target[PATH_MAX];
        ssize_t n = readlink(src, target, sizeof(target) - 1);
        if (n < 0) {
            warn("%s", src);
            status = 1;
            return;
        }
        target[n] = '\0';
        if (symlink(target, dst) &&
            (errno != EEXIST || unlink(dst) || symlink(target, dst))) {
            warn("%s", dst);
            status = 1;
            return;
        }
        if (preserve) {
            keep_attrs(dst, st, true);
        }
        return;
    }

    // -R: make fifos and devices
    if (rec && !S_ISREG(st->st_mode)) {
        if (exists) {
            unlink(dst);
        }
        if ((S_ISFIFO(st->st_mode) ? mkfifo(dst, st->st_mode & 07777)
                                   : mknod(dst, st->st_mode, st->st_rdev))) {
            warn("%s", dst);
            status = 1;
            return;
        }
        if (preserve) {
            keep_attrs(dst, st, false);
        }
        return;
    }

    // Open files
    int in = open(src, O_RDONLY);
    if (in < 0) {
        warn("%s", src);
        status = 1;
        return;
    }

    // Open the target
    int out = open(dst, O_WRONLY | O_TRUNC | (exists ? 0 : O_CREAT | O_EXCL),
                   st->st_mode & 0777);
    if (out < 0 && exists && force) {
        unlink(dst);
        out = open(dst, O_WRONLY | O_CREAT | O_EXCL, st->st_mode & 0777);
        exists = false;
    }
    if (out < 0) {
        warn("%s", dst);
        status = 1;
        close(in);
        return;
    }

    // Copy and close
    if (copy_data(in, src, out, dst)) {
        status = 1;
    }
    close(in);
    if (close(out)) {
        warn("%s", dst);
        status = 1;
    }
    if (preserve) {
        keep_attrs(dst, st, false);
    }
}

static void end_dir(const char *path, const FTSENT *e) {
    if (preserve) {
        keep_attrs(path, e->fts_statp, false);
    } else if (e->fts_number) {
        mode_t mask = umask(0);
        umask(mask);
        chmod(path, e->fts_statp->st_mode & 0777 & ~mask);
    }
}

static void copy_tree(char *src, const char *dst) {
    // Open tree
    char *argv[] = {src, nullptr};
    int opts = follow == 'L'
                   ? FTS_LOGICAL
                   : FTS_PHYSICAL | (follow == 'H' ? FTS_COMFOLLOW : 0);
    FTS *fts = fts_open(argv, opts | FTS_NOCHDIR, nullptr);
    FTSENT *e;
    size_t rootlen = strlen(src);
    if (!fts) {
        warn("%s", src);
        status = 1;
        return;
    }

    struct stat dsave;
    bool have_dst = !stat(dst, &dsave);

    // Copy files and directories
    while ((e = fts_read(fts))) {
        char path[PATH_MAX];
        if (snprintf(path, sizeof(path), "%s%s", dst, e->fts_path + rootlen) >=
            (int)sizeof(path)) {
            warnc(ENAMETOOLONG, "%s%s", dst, e->fts_path + rootlen);
            status = 1;
            fts_set(fts, e, FTS_SKIP);
            continue;
        }
        switch (e->fts_info) {
        case FTS_D: {
            if (have_dst && e->fts_statp->st_dev == dsave.st_dev &&
                e->fts_statp->st_ino == dsave.st_ino && e->fts_level > 0) {
                warnx("%s: cannot copy a directory into itself", e->fts_path);
                status = 1;
                fts_set(fts, e, FTS_SKIP);
                break;
            }
            struct stat ds;
            if (stat(path, &ds)) {
                if (mkdir(path, (e->fts_statp->st_mode & 0777) | S_IRWXU)) {
                    warn("%s", path);
                    status = 1;
                    fts_set(fts, e, FTS_SKIP);
                    break;
                }
                e->fts_number = 1;
            } else if (!S_ISDIR(ds.st_mode)) {
                warnx("%s: not a directory", path);
                status = 1;
                fts_set(fts, e, FTS_SKIP);
            }
            break;
        }
        case FTS_DP:
            end_dir(path, e);
            break;
        case FTS_DNR:
            end_dir(path, e);
            [[fallthrough]];
        case FTS_ERR:
        case FTS_NS:
            warnc(e->fts_errno, "%s", e->fts_path);
            status = 1;
            break;
        case FTS_DC:
            warnx("%s: directory cycle", e->fts_path);
            status = 1;
            break;
        default:
            copy_file(e->fts_path, path, e->fts_statp);
        }
    }
    fts_close(fts);
}

static void copy(char *src, const char *dst) {
    struct stat st;
    int r = (rec ? follow == 'L' || follow == 'H' : follow != 'P')
                ? stat(src, &st)
                : lstat(src, &st);
    if (r) {
        warn("%s", src);
        status = 1;
        return;
    }

    // Directory
    if (S_ISDIR(st.st_mode)) {
        if (!rec) {
            warnx("%s: is a directory", src);
            status = 1;
            return;
        }
        char rs[PATH_MAX], rd[PATH_MAX], parent[PATH_MAX];
        snprintf(parent, sizeof(parent), "%s", dst);
        char *slash = strrchr(parent, '/');
        if (slash) {
            slash == parent ? (void)(parent[1] = '\0') : (void)(*slash = '\0');
        }
        if (realpath(src, rs) && realpath(slash ? parent : ".", rd)) {
            size_t n = rs[1] ? strlen(rs) : 0;
            if (!strncmp(rd, rs, n) && (rd[n] == '/' || rd[n] == '\0')) {
                warnx("%s: cannot copy a directory into itself", src);
                status = 1;
                return;
            }
        }
        copy_tree(src, dst);
        return;
    }

    // File
    copy_file(src, dst, &st);
}

static const char *base_of(char *src) {
    size_t len = strlen(src);
    while (len > 1 && src[len - 1] == '/') {
        src[--len] = '\0';
    }
    const char *slash = strrchr(src, '/');
    const char *base = slash ? slash + 1 : src;
    return strcmp(base, "..") ? base : ".";
}

int main(int argc, char *argv[]) {
    // Parse options
    int c;
    while ((c = getopt(argc, argv, "fipRrHLP")) != -1) {
        switch (c) {
        case 'f':
            force = true;
            interactive = false;
            break;
        case 'i':
            interactive = true;
            force = false;
            break;
        case 'p':
            preserve = true;
            break;
        case 'R':
        case 'r':
            rec = true;
            break;
        case 'H':
        case 'L':
        case 'P':
            follow = c;
            break;
        default:
            goto usage;
        }
    }
    int n = argc - optind;
    if (n < 2) {
    usage:
        fputs("usage: cp [-Pfip] source target\n"
              "       cp [-Pfip] source... directory\n"
              "       cp -R [-H|-L|-P] [-fip] source... directory\n",
              stderr);
        return 1;
    }

    // Copy files
    char *target = argv[argc - 1];
    struct stat st;
    bool is_dir = !stat(target, &st) && S_ISDIR(st.st_mode);
    if (n == 2 && !is_dir) {
        base_of(argv[optind]);
        copy(argv[optind], target);
        return status;
    }
    if (!is_dir) {
        errx(1, "%s: not a directory", target);
    }
    for (int i = optind; i < argc - 1; i++) {
        char path[PATH_MAX];
        const char *base = base_of(argv[i]);
        if (snprintf(path, sizeof(path), "%s/%s", target, base) >=
            (int)sizeof(path)) {
            warnc(ENAMETOOLONG, "%s/%s", target, base);
            status = 1;
            continue;
        }
        copy(argv[i], path);
    }
    return status;
}
