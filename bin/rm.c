#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool force, interactive, recursive;
static int status;

static bool yes() {
    int c = getchar();
    int first = c;
    while (c != '\n' && c != EOF) {
        c = getchar();
    }
    return first == 'y' || first == 'Y';
}

static bool ask(const char *path, const struct stat *st, const char *what) {
    if (interactive) {
        fprintf(stderr, "rm: %s %s? ", what, path);
        return yes();
    }
    if (!force && !S_ISLNK(st->st_mode) && access(path, W_OK) &&
        isatty(STDIN_FILENO)) {
        fprintf(stderr, "rm: override protection for %s? ", path);
        return yes();
    }
    return true;
}

static bool never(const char *path, const struct stat *st) {
    size_t end = strlen(path);
    while (end > 1 && path[end - 1] == '/') {
        end--;
    }
    size_t at = end;
    while (at > 0 && path[at - 1] != '/') {
        at--;
    }
    size_t n = end - at;
    struct stat root;
    return (n == 1 && path[at] == '.') ||
           (n == 2 && path[at] == '.' && path[at + 1] == '.') ||
           (!stat("/", &root) && root.st_dev == st->st_dev &&
            root.st_ino == st->st_ino);
}

static void stays(FTSENT *e) {
    if (e->fts_level > 0) {
        e->fts_parent->fts_number = 1;
    }
}

static void failed(FTSENT *e, int why) {
    if (!(force && why == ENOENT)) {
        warnc(why, "%s", e->fts_path);
        status = 1;
        stays(e);
    }
}

static void rm_tree(char *path) {
    // Open tree
    char *argv[] = {path, nullptr};
    FTS *fts = fts_open(argv, FTS_PHYSICAL | FTS_NOCHDIR, nullptr);
    FTSENT *e;
    if (!fts) {
        warn("%s", path);
        status = 1;
        return;
    }

    // Remove files and directories
    while ((e = fts_read(fts))) {
        switch (e->fts_info) {
        case FTS_D:
            if (interactive &&
                !ask(e->fts_path, e->fts_statp, "descend into directory")) {
                fts_set(fts, e, FTS_SKIP);
                stays(e);
            }
            break;
        case FTS_DNR:
        case FTS_ERR:
        case FTS_NS:
            failed(e, e->fts_errno);
            break;
        case FTS_DP:
            if (e->fts_number ||
                !ask(e->fts_path, e->fts_statp, "remove directory")) {
                stays(e);
            } else if (rmdir(e->fts_accpath)) {
                failed(e, errno);
            }
            break;
        default:
            if (!ask(e->fts_path, e->fts_statp, "remove")) {
                stays(e);
            } else if (unlink(e->fts_accpath)) {
                failed(e, errno);
            }
        }
    }
    fts_close(fts);
}

int main(int argc, char **argv) {
    // Parse the options
    int c;
    while ((c = getopt(argc, argv, "fiRr")) != -1) {
        switch (c) {
        case 'f':
            force = 1, interactive = 0;
            break;
        case 'i':
            interactive = 1, force = 0;
            break;
        case 'R':
        case 'r':
            recursive = 1;
            break;
        default:
            fputs("usage: rm [-fiRr] file...\n", stderr);
            return 1;
        }
    }
    if (optind == argc && !force) {
        fputs("usage: rm [-fiRr] file...\n", stderr);
        return 1;
    }

    // Remove each operand
    for (int i = optind; i < argc; i++) {
        char *path = argv[i];
        struct stat st;
        if (lstat(path, &st)) {
            if (!force || errno != ENOENT) {
                warn("%s", path);
                status = 1;
            }
            continue;
        }
        if (never(path, &st)) {
            warnx("%s: may not be removed", path);
            status = 1;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (!recursive) {
                warnx("%s: is a directory", path);
                status = 1;
                continue;
            }
            rm_tree(path);
            continue;
        }
        if (ask(path, &st, "remove") && unlink(path)) {
            warn("%s", path);
            status = 1;
        }
    }
    return status;
}
