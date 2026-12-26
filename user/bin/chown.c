#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <fts.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uid_t uid = (uid_t)-1;
static gid_t gid = (gid_t)-1;
static int status;

static int number(const char *s, unsigned *id) {
    char *e;
    unsigned long v = strtoul(s, &e, 10);
    *id = v;
    return *s >= '0' && *s <= '9' && !*e && v < 0xffffffff;
}

static uid_t user(const char *s) {
    struct passwd *pw = getpwnam(s);
    if (pw) {
        return pw->pw_uid;
    }
    unsigned id;
    if (!number(s, &id)) {
        errx(1, "%s: no such user", s);
    }
    return id;
}

static gid_t group(const char *s) {
    struct group *gr = getgrnam(s);
    if (gr) {
        return gr->gr_gid;
    }
    unsigned id;
    if (!number(s, &id)) {
        errx(1, "%s: no such group", s);
    }
    return id;
}

static void change(const char *path, const char *shown, int nofollow) {
    if (fchownat(AT_FDCWD, path, uid, gid,
                 nofollow ? AT_SYMLINK_NOFOLLOW : 0)) {
        warn("%s", shown);
        status = 1;
    }
}

int main(int argc, char **argv) {
    // Choose chown or chgrp; parse the options
    const char *name = strrchr(argv[0], '/');
    int grp = !strcmp(name ? name + 1 : argv[0], "chgrp");
    int rec = 0, h = 0, follow = 'P', c;
    while ((c = getopt(argc, argv, "hRHLP")) != -1) {
        switch (c) {
        case 'h':
            h = 1;
            break;
        case 'R':
            rec = 1;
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
    if (argc - optind < 2) {
    usage:
        fprintf(
            stderr,
            "usage: %s [-h] %s file...\n       %s -R [-H|-L|-P] %s file...\n",
            grp ? "chgrp" : "chown", grp ? "group" : "owner[:group]",
            grp ? "chgrp" : "chown", grp ? "group" : "owner[:group]");
        return 1;
    }

    // Read the owner and the group
    char *spec = argv[optind++];
    if (grp) {
        gid = group(spec);
    } else {
        char *colon = strchr(spec, ':');
        if (colon) {
            *colon = 0;
            gid = group(colon + 1);
        }
        if (*spec || !colon) { // ":group" leaves the owner
            uid = user(spec);
        }
    }

    // Change each operand; -R walks the trees
    if (!rec) {
        for (int i = optind; i < argc; i++) {
            change(argv[i], argv[i], h);
        }
        return status;
    }
    int opts = follow == 'L'
                   ? FTS_LOGICAL
                   : FTS_PHYSICAL | (follow == 'H' ? FTS_COMFOLLOW : 0);
    FTS *fts = fts_open(argv + optind, opts | FTS_NOCHDIR, NULL);
    if (!fts) {
        err(1, "fts_open");
    }
    FTSENT *e;
    while ((e = fts_read(fts))) {
        switch (e->fts_info) {
        case FTS_DP:
            break; // done on the way in
        case FTS_DNR:
        case FTS_ERR:
        case FTS_NS:
            errno = e->fts_errno;
            warn("%s", e->fts_path);
            status = 1;
            break;
        case FTS_D:
        default:
            // -P: a link itself; -H: an operand's link followed, the rest not.
            change(e->fts_accpath, e->fts_path,
                   e->fts_info == FTS_SL || e->fts_info == FTS_SLNONE);
        }
    }
    fts_close(fts);
    return status;
}
