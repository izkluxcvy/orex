#include <err.h>
#include <fts.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void *set;
static int status;

static void change(const char *path, const char *shown, mode_t old) {
    if (chmod(path, getmode(set, old))) {
        warn("%s", shown);
        status = 1;
    }
}

int main(int argc, char *argv[]) {
    // Parse options
    bool rec = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        if (strspn(argv[i] + 1, "R") != strlen(argv[i] + 1)) {
            break;
        }
        rec = true;
    }
    if (argc - i < 2) {
        fputs("usage: chmod [-R] mode file...\n", stderr);
        return 1;
    }
    if (!(set = setmode(argv[i]))) {
        errx(1, "%s: bad mode", argv[i]);
    }
    i++;

    // Change files
    if (!rec) {
        for (; i < argc; i++) {
            struct stat st;
            if (stat(argv[i], &st)) {
                warn("%s", argv[i]);
                status = 1;
                continue;
            }
            change(argv[i], argv[i], st.st_mode);
        }
        return status;
    }
    FTS *fts =
        fts_open(argv + i, FTS_PHYSICAL | FTS_COMFOLLOW | FTS_NOCHDIR, nullptr);
    if (!fts) {
        err(1, "fts_open");
    }
    FTSENT *e;
    while ((e = fts_read(fts))) {
        switch (e->fts_info) {
        case FTS_DP:
        case FTS_SL:
        case FTS_SLNONE:
            break;
        case FTS_DNR:
        case FTS_ERR:
        case FTS_NS:
            warnc(e->fts_errno, "%s", e->fts_path);
            status = 1;
            break;
        default:
            change(e->fts_accpath, e->fts_path, e->fts_statp->st_mode);
        }
    }
    fts_close(fts);
    return status;
}
