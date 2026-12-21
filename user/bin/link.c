#include <err.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
    const char *name = strrchr(argv[0], '/');
    bool un = !strcmp(name ? name + 1 : argv[0], "unlink");
    int i = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1;
    if (argc - i != (un ? 1 : 2)) {
        fputs(un ? "usage: unlink file\n" : "usage: link source target\n",
              stderr);
        return 1;
    }
    if (un ? unlink(argv[i]) : link(argv[i], argv[i + 1])) {
        err(1, "%s", un ? argv[i] : argv[i + 1]);
    }
    return 0;
}
