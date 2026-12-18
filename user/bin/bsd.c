#include <err.h>
#include <errno.h>
#include <fts.h>
#include <glob.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv) {

    const char *errstr;
    long long n = argc > 1 ? strtonum(argv[1], 1, 100, &errstr) : 3;
    if (argc > 1 && errstr) {
        errx(1, "count %s: %s", argv[1], errstr);
    }
    printf("%s: count %lld, a die %u\n", getprogname(), n,
           arc4random_uniform(6) + 1);

    void *set = setmode("u+x,go=r");
    char buf[12];
    strmode(S_IFREG | getmode(set, 0640), buf);
    printf("0640 with u+x,go=r: %04o %s\n", getmode(set, 0640), buf);
    free(set);

    char line[] = "root:x:0:0", *p = line, *f;
    while ((f = strsep(&p, ":")) != NULL) {
        printf("[%s]", f);
    }
    printf(", signal 15 is %s\n", sys_signame[15]);

    glob_t g;
    if (glob("/etc/{passwd,group,nonesuch}", GLOB_BRACE, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            printf("glob: %s\n", g.gl_pathv[i]);
        }
        globfree(&g);
    }

    char *dirs[] = {"/etc", NULL};
    FTS *t = fts_open(dirs, FTS_PHYSICAL, NULL);
    for (FTSENT *e; t && (e = fts_read(t)) != NULL && n > 0;) {
        if (e->fts_info == FTS_F) {
            printf("fts: %s, %lld bytes, depth %d\n", e->fts_path,
                   (long long)e->fts_statp->st_size, (int)e->fts_level);
            n--;
        }
    }
    fts_close(t);

    struct statfs sf;
    if (statfs("/", &sf) == 0) {
        printf("statfs: / is %s, %llu of %llu blocks free\n", sf.f_fstypename,
               (unsigned long long)sf.f_bfree, (unsigned long long)sf.f_blocks);
    }

    char tmp[] = "/tmp/bsdXXXXXX.txt";
    int fd = mkstemps(tmp, 4);
    if (fd < 0) {
        err(1, "mkstemps");
    }
    printf("mkstemps: %s\n", tmp);
    unlink(tmp);
    close(fd);

    errno = ENOENT;
    warn("and warn says");
    return 0;
}
