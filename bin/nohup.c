#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    // Send output away from the terminal; ignore SIGHUP
    int i = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1;
    if (i >= argc) {
        fputs("usage: nohup utility [argument...]\n", stderr);
        return 127;
    }
    if (isatty(STDOUT_FILENO)) {
        int fd = open("nohup.out", O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd < 0) {
            const char *home = getenv("HOME");
            char path[PATH_MAX];
            snprintf(path, sizeof path, "%s/nohup.out", home ? home : "");
            if (!home ||
                (fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0600)) < 0) {
                err(127, "nohup.out");
            }
            fprintf(stderr, "nohup: appending output to %s\n", path);
        } else {
            fputs("nohup: appending output to nohup.out\n", stderr);
        }
        dup2(fd, STDOUT_FILENO);
        close(fd);
    }
    if (isatty(STDERR_FILENO)) {
        dup2(STDOUT_FILENO, STDERR_FILENO);
    }
    signal(SIGHUP, SIG_IGN);

    // Run it
    execvp(argv[i], argv + i);
    int e = errno;
    fprintf(stderr, "nohup: %s: %s\n", argv[i], strerror(e));
    return e == ENOENT ? 127 : 126;
}
