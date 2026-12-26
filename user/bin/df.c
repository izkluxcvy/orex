#include <err.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "size.h"

static char *mnt_fs[64], *mnt_path[64];
static int nmnt;

static char *unescape(char *s) {
    char *to = s;
    for (const char *p = s; *p; to++) {
        unsigned c;
        int n = 0;
        if (sscanf(p, "\\%3o%n", &c, &n) == 1 && n == 4) {
            *to = c, p += 4;
        } else {
            *to = *p++;
        }
    }
    *to = 0;
    return s;
}

static void read_mounts(void) {
    FILE *f = fopen("/proc/mounts", "r");
    char fs[64], path[PATH_MAX], line[PATH_MAX + 128];
    while (f && nmnt < 64 && fgets(line, sizeof line, f)) {
        if (sscanf(line, "%63s %4095s", fs, path) == 2) {
            mnt_fs[nmnt] = strdup(fs),
            mnt_path[nmnt++] = strdup(unescape(path));
        }
    }
    f ? fclose(f) : 0;
}

static const char *fs_name(const char *mnt) {
    for (int i = 0; i < nmnt; i++) {
        if (!strcmp(mnt_path[i], mnt) &&
            mnt_fs[i]) { // none without /proc/mounts
            return mnt_fs[i];
        }
    }
    return mnt;
}

static void mount_point(const char *path, char *out, size_t size) {
    // Find the path's directory
    char buf[PATH_MAX];
    struct stat st, up;
    if (!realpath(path, buf) || stat(buf, &st)) {
        snprintf(out, size, "%s", path);
        return;
    }
    if (!S_ISDIR(st.st_mode)) {
        char *s = strrchr(buf, '/');
        s == buf ? (void)(buf[1] = 0) : (void)(*s = 0);
    }

    // Go up while on the same device
    while (strcmp(buf, "/")) {
        char parent[PATH_MAX];
        snprintf(parent, sizeof parent, "%s", buf);
        char *s = strrchr(parent, '/');
        s == parent ? (void)(parent[1] = 0) : (void)(*s = 0);
        if (stat(parent, &up) || up.st_dev != st.st_dev) {
            break;
        }
        memcpy(buf, parent, strlen(parent) + 1);
    }
    snprintf(out, size, "%s", buf);
}

int main(int argc, char **argv) {
    // Parse the options
    int human = 0, kilo = 0, portable = 0, total = 0, c;
    while ((c = getopt(argc, argv, "hkPt")) != -1) {
        switch (c) {
        case 'h':
            human = 1;
            break;
        case 'k':
            kilo = 1, human = 0;
            break;
        case 'P':
            portable = 1;
            break;
        case 't':
            total = 1;
            break;
        default:
            fputs("usage: df [-h|-k] [-P|-t] [file...]\n", stderr);
            return 1;
        }
    }
    (void)total; // -t's totals are the same columns here

    // Read the mounts, or take the operands
    read_mounts();
    if (!nmnt) { // no /proc: the ones orex mounts at start
        static char *known[] = {"/", "/dev", "/dev/shm"};
        for (int i = 0; i < 3; i++) {
            if (!access(known[i], F_OK)) {
                mnt_path[nmnt++] = known[i];
            }
        }
    }
    const char **ops =
        optind < argc ? (const char **)argv + optind : (const char **)mnt_path;
    int nops = optind < argc ? argc - optind : nmnt;

    // Print a line for each
    unsigned long unit = human ? 1 : kilo ? 1024 : 512;
    int status = 0, header = 0;
    for (int i = 0; i < nops; i++) {
        struct statvfs s;
        if (statvfs(ops[i], &s)) {
            warn("%s", ops[i]);
            status = 1;
            continue;
        }
        unsigned long long frag = s.f_frsize ? s.f_frsize : s.f_bsize;
        unsigned long long size = (unsigned long long)s.f_blocks * frag / unit;
        unsigned long long avail = (unsigned long long)s.f_bavail * frag / unit;
        unsigned long long used =
            ((unsigned long long)s.f_blocks - s.f_bfree) * frag / unit;
        unsigned long long cap =
            used + avail ? (used * 100 + used + avail - 1) / (used + avail) : 0;
        if (!header++) { // only if there is something under it
            printf("Filesystem %s Used Available Capacity Mounted on\n",
                   human  ? "Size"
                   : kilo ? "1024-blocks"
                          : "512-blocks");
        }
        char mnt[PATH_MAX];
        mount_point(ops[i], mnt, sizeof mnt);
        char all[32], taken[32], left[32];
        size_text(all, sizeof all, size, human);
        size_text(taken, sizeof taken, used, human);
        size_text(left, sizeof left, avail, human);
        printf("%s %s %s %s %llu%% %s\n", fs_name(mnt), all, taken, left, cap,
               mnt);
    }
    (void)portable;
    return fflush(stdout) ? 1 : status;
}
