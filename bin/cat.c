#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int copy(int fd, const char *name) {
    // Read buffer
    char buf[65536];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) != 0) {
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            warn("%s", name);
            return 1;
        }

        // Write buffer
        for (ssize_t done = 0; done < n;) {
            ssize_t w = write(STDOUT_FILENO, buf + done, (size_t)(n - done));
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                err(1, "stdout");
            }
            done += w;
        }
    }
    return 0;
}

int main(int argc, char *argv[]) {
    // Parse arguments
    int c;
    while ((c = getopt(argc, argv, "u")) != -1) {
        if (c != 'u') {
            fputs("usage: cat [-u] [file...]\n", stderr);
            return 1;
        }
    }

    // If no files, copy stdin
    if (optind == argc) {
        return copy(STDIN_FILENO, "stdin");
    }

    // Copy each file
    int status = 0;
    for (int i = optind; i < argc; i++) {
        if (!strcmp(argv[i], "-")) {
            status |= copy(STDIN_FILENO, "stdin");
            continue;
        }
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            warn("%s", argv[i]);
            status = 1;
            continue;
        }
        status |= copy(fd, argv[i]);
        close(fd);
    }
    return status;
}
