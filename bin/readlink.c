#include <err.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
    // Parse arguments
    const char *name = strrchr(argv[0], '/');
    bool real = !strcmp(name ? name + 1 : argv[0], "realpath");
    bool nonl = false, must = false;
    int c;
    while ((c = getopt(argc, argv, real ? "Ee" : "n")) != -1) {
        switch (c) {
        case 'n':
            nonl = true;
            break;
        case 'e':
            must = true;
            break;
        case 'E':
            must = false;
            break;
        default:
            goto usage;
        }
    }
    if (real ? argc - optind < 1 : argc - optind != 1) {
    usage:
        fputs(real ? "usage: realpath [-eE] file...\n"
                   : "usage: readlink [-n] file\n",
              stderr);
        return 1;
    }

    // readlink: read the one link
    if (!real) {
        char buf[PATH_MAX];
        ssize_t n = readlink(argv[optind], buf, sizeof buf);
        if (n < 0) {
            err(1, "%s", argv[optind]);
        }
        printf("%.*s%s", (int)n, buf, nonl ? "" : "\n");
        return 0;
    }

    // realpath: resolve each operand
    int status = 0;
    for (int i = optind; i < argc; i++) {
        char buf[PATH_MAX];
        char *r = realpath(argv[i], buf);
        if (!r && !must) { // -E: the last component need not exist
            char dir[PATH_MAX];
            snprintf(dir, sizeof dir, "%s", argv[i]);
            char *slash = strrchr(dir, '/');
            const char *last = slash ? slash + 1 : dir;
            char full[PATH_MAX];
            if (slash) {
                *slash = 0;
            }
            if (*last && strcmp(last, ".") && strcmp(last, "..") &&
                realpath(slash ? (dir[0] ? dir : "/") : ".", full)) {
                size_t fl = strlen(full);
                snprintf(buf, sizeof buf, "%s%s%s", full, fl > 1 ? "/" : "",
                         last);
                r = buf;
            }
        }
        if (!r) {
            warn("%s", argv[i]);
            status = 1;
            continue;
        }
        puts(r);
    }
    return status;
}
