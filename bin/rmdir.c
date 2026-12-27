#include <err.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
    // Parse arguments
    bool parents = false;
    int status = 0;
    int c;
    while ((c = getopt(argc, argv, "p")) != -1) {
        if (c != 'p') {
            fputs("usage: rmdir [-p] dir...\n", stderr);
            return 1;
        }
        parents = true;
    }
    if (optind == argc) {
        fputs("usage: rmdir [-p] dir...\n", stderr);
        return 1;
    }

    // Remove each directory
    for (int i = optind; i < argc; i++) {
        char *p = argv[i];
        for (;;) {
            if (rmdir(p)) {
                warn("%s", p);
                status = 1;
                break;
            }
            if (!parents) {
                break;
            }
            char *s = strrchr(p, '/');
            while (s && s > p && s[1] == '\0') {
                *s = '\0';
                s = strrchr(p, '/');
            }
            if (!s || s == p) {
                break;
            }
            while (s > p && s[-1] == '/') {
                s--;
            }
            *s = '\0';
        }
    }
    return status;
}
