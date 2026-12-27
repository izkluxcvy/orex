#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv) {
    int silent = 0, c;
    while ((c = getopt(argc, argv, "s")) != -1) {
        if (c != 's') {
            fputs("usage: tty\n", stderr);
            return 1;
        }
        silent = 1;
    }
    const char *name = ttyname(STDIN_FILENO);
    if (!silent) {
        puts(name ? name : "not a tty");
    }
    return name ? 0 : 1;
}
