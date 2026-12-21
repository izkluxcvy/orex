#include <err.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int portable, strict;

static int check(const char *path) {
    // -P: reject empty, or a component starting with -
    size_t len = strlen(path);
    if (strict && (len == 0 || strstr(path, "/-") || path[0] == '-')) {
        warnx("%s: %s", path,
              len ? "a component begins with -" : "empty pathname");
        return 1;
    }

    // Check the whole length
    long path_max = portable ? _POSIX_PATH_MAX : PATH_MAX;
    if ((long)len >= path_max) {
        warnx("%s: longer than %ld bytes", path, path_max - 1);
        return 1;
    }

    // Check each component
    const char *p = path;
    char prefix[PATH_MAX + 1];
    while (*p) {
        while (*p == '/') {
            p++;
        }
        size_t n = strcspn(p, "/");
        if (!n) {
            break;
        }

        // Find its length limit; -p: portable characters only
        long name_max = NAME_MAX;
        if (portable) {
            name_max = _POSIX_NAME_MAX;
            for (size_t i = 0; i < n; i++) {
                char c = p[i];
                if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                      c == '-')) {
                    warnx("%s: %.*s: not in the portable character set", path,
                          (int)n, p);
                    return 1;
                }
            }
        } else {
            // The limit where the component would be, if that directory is
            // there.
            snprintf(prefix, sizeof prefix, "%.*s", (int)(p - path), path);
            long v = pathconf(prefix[0] ? prefix : ".", _PC_NAME_MAX);
            if (v > 0) {
                name_max = v;
            }
        }

        // Too long?
        if ((long)n > name_max) {
            warnx("%s: %.*s: longer than %ld bytes", path, (int)n, p, name_max);
            return 1;
        }

        // Check for a directory on the way that cannot be searched
        if (!portable) { // a directory on the way that cannot be searched
            snprintf(prefix, sizeof prefix, "%.*s", (int)(p - path + (long)n),
                     path);
            struct stat st;
            if (p[n] == '/' && !stat(prefix, &st) && S_ISDIR(st.st_mode) &&
                access(prefix, X_OK)) {
                warnx("%s: %s: not searchable", path, prefix);
                return 1;
            }
            if (lstat(prefix, &st) && errno != ENOENT) {
                warn("%s", prefix);
                return 1;
            }
        }
        p += n;
    }
    return 0;
}

int main(int argc, char **argv) {
    int c;
    while ((c = getopt(argc, argv, "pP")) != -1) {
        switch (c) {
        case 'p':
            portable = 1;
            break;
        case 'P':
            strict = 1;
            break;
        default:
            fputs("usage: pathchk [-p] [-P] pathname...\n", stderr);
            return 1;
        }
    }
    if (optind == argc) {
        fputs("usage: pathchk [-p] [-P] pathname...\n", stderr);
        return 1;
    }
    int status = 0;
    for (int i = optind; i < argc; i++) {
        status |= check(argv[i]);
    }
    return status;
}
