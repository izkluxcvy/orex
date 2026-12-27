#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc > 2) {
        fprintf(stderr, "usage: hostname [name]\n");
        return 2;
    }
    if (argc == 2) {
        if (sethostname(argv[1], strlen(argv[1])) != 0) {
            fprintf(stderr, "hostname: %s\n", strerror(errno));
            return 1;
        }
        return 0;
    }
    struct utsname u;
    uname(&u);
    puts(u.nodename);
    return 0;
}
