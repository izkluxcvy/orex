#include <err.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
    // Parse arguments
    bool parents = false;
    int c;
    int status = 0;
    const char *mode_s = nullptr;
    while ((c = getopt(argc, argv, "pm:")) != -1) {
        switch (c) {
        case 'p':
            parents = true;
            break;
        case 'm':
            mode_s = optarg;
            break;
        default:
            fputs("usage: mkdir [-p] [-m mode] dir...\n", stderr);
            return 1;
        }
    }
    if (optind == argc) {
        fputs("usage: mkdir [-p] [-m mode] dir...\n", stderr);
        return 1;
    }

    // Parse mode
    mode_t mask = umask(0);
    umask(mask);
    mode_t mode = 0777 & ~mask;
    if (mode_s) {
        void *set = setmode(mode_s);
        if (!set) {
            errx(1, "%s: bad mode", mode_s);
        }
        mode = getmode(set, 0777);
        free(set);
    }
    mode_t pmode = (0777 & ~mask) | S_IWUSR | S_IXUSR;

    // Create each directory
    for (int i = optind; i < argc; i++) {
        char *path = argv[i];
        if (parents) {
            for (char *s = path + 1; *s; s++) {
                if (*s != '/' || s[-1] == '/') {
                    continue;
                }
                *s = '\0';
                struct stat st;
                if (mkdir(path, pmode) && errno != EEXIST) {
                    warn("%s", path);
                    status = 1;
                } else if (!stat(path, &st) && !S_ISDIR(st.st_mode)) {
                    warnx("%s: not a directory", path);
                    status = 1;
                }
                *s = '/';
            }
        }
        struct stat st;
        if (mkdir(path, mode)) {
            if (!(parents && errno == EEXIST && !stat(path, &st) &&
                  S_ISDIR(st.st_mode))) {
                warn("%s", path);
                status = 1;
            }
            continue;
        }
        if (mode_s && chmod(path, mode)) {
            warn("%s", path);
            status = 1;
        }
    }
    return status;
}
