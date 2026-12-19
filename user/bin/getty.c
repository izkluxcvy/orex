#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <termios.h>
#include <unistd.h>

static void issue(const char *tty) {
    // Open /etc/issue
    FILE *f = fopen("/etc/issue", "r");
    if (!f) {
        return;
    }

    // Copy it, with filling in \x
    struct utsname u;
    uname(&u);
    for (int c; (c = getc(f)) != EOF;) {
        if (c != '\\') {
            putchar(c);
            continue;
        }
        switch (c = getc(f)) {
        case 'n':
            fputs(u.nodename, stdout);
            break;
        case 's':
            fputs(u.sysname, stdout);
            break;
        case 'r':
            fputs(u.release, stdout);
            break;
        case 'm':
            fputs(u.machine, stdout);
            break;
        case 'l':
            fputs(tty, stdout);
            break;
        case EOF:
            break;
        default:
            putchar(c);
        }
    }
    fclose(f);
}

int main(int argc, char **argv) {
    // Parse options
    const char *autologin = nullptr;
    int c;
    while ((c = getopt(argc, argv, "a:")) != -1) {
        if (c != 'a') {
            fprintf(stderr, "usage: getty [-a user] tty [term]\n");
            return 2;
        }
        autologin = optarg;
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: getty [-a user] tty [term]\n");
        return 2;
    }
    const char *tty = argv[optind];
    const char *term = optind + 1 < argc ? argv[optind + 1] : nullptr;
    char path[64];
    snprintf(path, sizeof(path), "%s%s", tty[0] == '/' ? "" : "/dev/", tty);

    // Make session
    setsid();
    int fd = open(path, O_RDWR);
    if (fd < 0) {
        perror(path);
        sleep(10);
        return 1;
    }
    dup2(fd, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (fd > 2) {
        close(fd);
    }

    // Set terminal attributes
    struct termios t;
    if (tcgetattr(0, &t) == 0) {
        t.c_iflag |= ICRNL | IXON;
        t.c_oflag |= OPOST | ONLCR;
        t.c_lflag |= ISIG | ICANON | ECHO | ECHOE | ECHOK | IEXTEN;
        tcsetattr(0, TCSANOW, &t);
    }
    setenv("TERM",
           term                                            ? term
           : strcmp(tty, "console") && strcmp(tty, "tty0") ? "vt100"
                                                           : "orex",
           1);

    // Get name
    if (autologin) {
        execl("/bin/login", "login", "-f", autologin, (char *)nullptr);
        perror("getty: /bin/login");
        return 1;
    }
    struct utsname u;
    uname(&u);
    char name[64];
    for (;;) {
        printf("\n");
        issue(tty);
        printf("%s login: ", u.nodename);
        fflush(stdout);
        if (!fgets(name, sizeof(name), stdin)) {
            return 0;
        }
        name[strcspn(name, "\n")] = 0;
        if (name[0] && name[0] != '-') {
            break;
        }
    }
    execl("/bin/login", "login", "--", name, (char *)nullptr);
    perror("getty: /bin/login");
    return 1;
}
