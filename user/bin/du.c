#include <err.h>
#include <errno.h>
#include <fts.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "size.h"

struct seen {
    dev_t dev;
    ino_t ino;
};
static struct seen *seen;
static size_t nseen, capseen;

static int counted(const struct stat *st) {
    for (size_t i = 0; i < nseen; i++) {
        if (seen[i].dev == st->st_dev && seen[i].ino == st->st_ino) {
            return 1;
        }
    }
    if (nseen == capseen) {
        seen = realloc(seen,
                       (capseen = capseen ? 2 * capseen : 64) * sizeof *seen);
        if (!seen) {
            err(1, NULL);
        }
    }
    seen[nseen++] = (struct seen){st->st_dev, st->st_ino};
    return 0;
}

int main(int argc, char **argv) {
    // Parse the options
    int all = 0, sum_only = 0, kilo = 0, human = 0, xdev = 0, follow = 0, c;
    while ((c = getopt(argc, argv, "ashkxHL")) != -1) {
        switch (c) {
        case 'a':
            all = 1, sum_only = 0;
            break;
        case 's':
            sum_only = 1, all = 0;
            break;
        case 'h':
            human = 1;
            break;
        case 'k':
            kilo = 1, human = 0;
            break;
        case 'x':
            xdev = 1;
            break;
        case 'H':
        case 'L':
            follow = c;
            break;
        default:
            fputs("usage: du [-a|-s] [-h|-k] [-x] [-H|-L] [file...]\n", stderr);
            return 1;
        }
    }

    // Walk the trees
    static char *dot[] = {".", NULL};
    char **ops = optind < argc ? argv + optind : dot;
    int opts = follow == 'L'
                   ? FTS_LOGICAL
                   : FTS_PHYSICAL | (follow == 'H' ? FTS_COMFOLLOW : 0);
    FTS *fts = fts_open(ops, opts | FTS_NOCHDIR | (xdev ? FTS_XDEV : 0), NULL);
    if (!fts) {
        err(1, "fts_open");
    }

    // Print each entry's size
    int status = 0;
    FTSENT *e;
    while ((e = fts_read(fts))) {
        long long b = 0;
        switch (e->fts_info) {
        case FTS_D:
            continue;
        case FTS_DNR:
        case FTS_ERR:
        case FTS_NS:
            errno = e->fts_errno;
            warn("%s", e->fts_path);
            status = 1;
            continue;
        case FTS_DC:
            continue;
        case FTS_DP:
            b = (long long)e->fts_statp->st_blocks + e->fts_number;
            break;
        default:
            b = e->fts_statp->st_blocks;
            if ((follow == 'L' || e->fts_statp->st_nlink > 1) &&
                counted(e->fts_statp)) {
                b = 0;
            }
        }
        if (e->fts_parent && e->fts_level > 0) {
            e->fts_parent->fts_number += b;
        }
        long long shown = human ? b * 512 : kilo ? (b + 1) / 2 : b;
        if (e->fts_info == FTS_DP ? !sum_only || e->fts_level == 0
                                  : all || e->fts_level == 0) {
            char num[32];
            size_text(num, sizeof num, shown, human);
            printf("%s\t%s\n", num, e->fts_path);
        }
    }
    fts_close(fts);
    return fflush(stdout) ? 1 : status;
}
