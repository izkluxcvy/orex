#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int write_all(int fd, const char *p, ssize_t n) {
    while (n > 0) {
        ssize_t w = write(fd, p, (size_t)n);
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        p += w;
        n -= w;
    }
    return 0;
}

int main(int argc, char *argv[]) {
    // Parse arguments
    bool append = false;
    int c;
    while ((c = getopt(argc, argv, "ai")) != -1) {
        switch (c) {
        case 'a':
            append = true;
            break;
        case 'i':
            signal(SIGINT, SIG_IGN);
            break;
        default:
            fputs("usage: tee [-ai] [file...]\n", stderr);
            return 1;
        }
    }

    // Open files
    int n = argc - optind;
    int status = 0;
    int *fds = calloc((size_t)n + 1, sizeof(*fds));
    if (!fds) {
        err(1, nullptr);
    }
    fds[0] = STDOUT_FILENO;
    for (int i = 0; i < n; i++) {
        fds[i + 1] =
            open(argv[optind + i],
                 O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0666);
        if (fds[i + 1] < 0) {
            warn("%s", argv[optind + i]);
            status = 1;
        }
    }

    // Copy to each file
    char buf[8192];
    ssize_t r;
    while ((r = read(STDIN_FILENO, buf, sizeof(buf))) != 0) {
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            warn("stdin");
            status = 1;
            break;
        }
        for (int i = 0; i <= n; i++) {
            if (fds[i] >= 0 && write_all(fds[i], buf, r) < 0) {
                warn("%s", i ? argv[optind + i - 1] : "stdout");
                fds[i] = -1;
                status = 1;
            }
        }
    }
    for (int i = 1; i <= n; i++) {
        if (fds[i] >= 0 && close(fds[i]) < 0) {
            warn("%s", argv[optind + i - 1]);
            status = 1;
        }
    }
    return status;
}
