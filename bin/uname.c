#include <err.h>
#include <stdio.h>
#include <sys/utsname.h>
#include <unistd.h>

int main(int argc, char **argv) {
    // Parse the options
    int flags = 0, c;
    while ((c = getopt(argc, argv, "amnrsv")) != -1) {
        switch (c) {
        case 'a':
            flags |= 0x1f;
            break;
        case 's':
            flags |= 1;
            break;
        case 'n':
            flags |= 2;
            break;
        case 'r':
            flags |= 4;
            break;
        case 'v':
            flags |= 8;
            break;
        case 'm':
            flags |= 16;
            break;
        default:
            fputs("usage: uname [-amnrsv]\n", stderr);
            return 1;
        }
    }
    if (optind != argc) {
        fputs("usage: uname [-amnrsv]\n", stderr);
        return 1;
    }

    // Print the fields asked for
    struct utsname u;
    if (uname(&u)) {
        err(1, "uname");
    }
    if (!flags) {
        flags = 1;
    }
    const char *f[] = {u.sysname, u.nodename, u.release, u.version, u.machine};
    const char *sep = "";
    for (int k = 0; k < 5; k++) {
        if (flags & (1 << k)) {
            printf("%s%s", sep, f[k]), sep = " ";
        }
    }
    putchar('\n');
    return 0;
}
