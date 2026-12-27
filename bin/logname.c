#include <stdio.h>
#include <unistd.h>

int main(int argc, char *argv[]) {
    (void)argv;
    if (argc > 1) {
        fputs("usage: logname\n", stderr);
        return 1;
    }
    const char *name = getlogin();
    if (!name) {
        fputs("logname: no login name\n", stderr);
        return 1;
    }
    puts(name);
    return 0;
}
