#include <err.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv) {
    // Check the operand
    int i = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1;
    if (argc - i > 1 ||
        (argc - i == 1 && strcmp(argv[i], "y") && strcmp(argv[i], "n"))) {
        fputs("usage: mesg [y|n]\n", stderr);
        return 2;
    }

    // Find our terminal
    const char *tty = NULL;
    for (int fd = 0; fd <= 2 && !tty; fd++) {
        tty = ttyname(fd);
    }
    struct stat st;
    if (!tty || stat(tty, &st)) {
        errx(2, "no terminal");
    }

    // Show it, or set it
    if (argc - i == 0) {
        int yes = !!(st.st_mode & S_IWGRP);
        puts(yes ? "is y" : "is n");
        return yes ? 0 : 1;
    }
    int yes = argv[i][0] == 'y';
    mode_t mode =
        yes ? st.st_mode | S_IWGRP : st.st_mode & ~(mode_t)(S_IWGRP | S_IWOTH);
    if (chmod(tty, mode & 07777)) {
        err(2, "%s", tty);
    }
    return yes ? 0 : 1;
}
