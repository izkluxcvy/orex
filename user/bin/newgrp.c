#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <paths.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static int read_password(char *buf, size_t size) {
    // Open terminal
    int fd = open("/dev/tty", O_RDWR);
    if (fd < 0) {
        return -1;
    }

    // Echo off
    struct termios t, quiet;
    bool have = tcgetattr(fd, &t) == 0;
    if (have) {
        quiet = t;
        quiet.c_lflag &= ~(tcflag_t)(ECHO | ECHONL);
        tcsetattr(fd, TCSAFLUSH, &quiet);
    }

    // Read a line
    write(fd, "Password: ", 10);
    size_t n = 0;
    char c;
    while (read(fd, &c, 1) == 1 && c != '\n') {
        if (n + 1 < size) {
            buf[n++] = c;
        }
    }
    buf[n] = '\0';
    write(fd, "\n", 1);

    // Restore terminal
    if (have) {
        tcsetattr(fd, TCSAFLUSH, &t);
    }
    close(fd);
    return 0;
}

static bool member(const struct passwd *pw, const struct group *gr) {
    if (pw->pw_gid == gr->gr_gid) {
        return true;
    }
    for (char **m = gr->gr_mem; *m; m++) {
        if (!strcmp(*m, pw->pw_name)) {
            return true;
        }
    }
    return false;
}

static struct group *find_group(const char *s) {
    struct group *gr = getgrnam(s);
    char *end;
    unsigned long id = strtoul(s, &end, 10);
    return gr || !*s || *end ? gr : getgrgid((gid_t)id);
}

static int change(const struct group *gr) {
    gid_t list[NGROUPS_MAX + 1];
    int n = getgroups(NGROUPS_MAX, list);
    if (n < 0) {
        return -1;
    }
    int k = 0;
    while (k < n && list[k] != gr->gr_gid) {
        k++;
    }
    if (k == n) {
        list[n++] = gr->gr_gid;
    }
    return setgroups((size_t)n, list) || setgid(gr->gr_gid) ? -1 : 0;
}

int main(int argc, char **argv) {
    // Parse options
    int login = 0, c;
    while ((c = getopt(argc, argv, "l")) != -1) {
        if (c != 'l') {
            fputs("usage: newgrp [-l] [group]\n", stderr);
            return 1;
        }
        login = 1;
    }
    if (optind + 1 < argc) {
        fputs("usage: newgrp [-l] [group]\n", stderr);
        return 1;
    }

    // Find who we are
    struct passwd *pw = getpwuid(getuid());
    if (!pw) {
        fputs("newgrp: who are you?\n", stderr);
        return 1;
    }
    char *name = strdup(pw->pw_name), *home = strdup(pw->pw_dir);
    char *shell =
        strdup(pw->pw_shell && *pw->pw_shell ? pw->pw_shell : _PATH_BSHELL);
    gid_t base = pw->pw_gid;

    // Choose group
    if (optind == argc) {
        if (setgid(base) || initgroups(name, base)) {
            fprintf(stderr, "newgrp: %s\n", strerror(errno));
        }
    } else {
        struct group *gr = find_group(argv[optind]);
        if (!gr) {
            fprintf(stderr, "newgrp: %s: no such group\n", argv[optind]);
        } else {
            int ok = getuid() == 0 || member(pw, gr);
            if (!ok && gr->gr_passwd && *gr->gr_passwd &&
                strcmp(gr->gr_passwd, "x") && strcmp(gr->gr_passwd, "*")) {
                char pass[256];
                char *hash = read_password(pass, sizeof pass)
                                 ? NULL
                                 : crypt(pass, gr->gr_passwd);
                ok = hash && !strcmp(hash, gr->gr_passwd);
                memset(pass, 0, sizeof pass);
            }
            if (!ok) {
                fprintf(stderr, "newgrp: %s: Permission denied\n", gr->gr_name);
            } else if (change(gr)) {
                fprintf(stderr, "newgrp: %s\n", strerror(errno));
            }
        }
    }

    if (setuid(getuid())) {
        fprintf(stderr, "newgrp: %s\n", strerror(errno));
        return 1;
    }

    // Run shell
    const char *base_name =
        strrchr(shell, '/') ? strrchr(shell, '/') + 1 : shell;
    char arg0[256];
    snprintf(arg0, sizeof arg0, "%s%s", login ? "-" : "", base_name);
    if (login) {
        const char *term = getenv("TERM");
        char *keep = term ? strdup(term) : NULL;
        clearenv();
        keep ? setenv("TERM", keep, 1) : 0;
        setenv("HOME", home, 1), setenv("SHELL", shell, 1),
            setenv("USER", name, 1);
        setenv("LOGNAME", name, 1), setenv("PATH", _PATH_DEFPATH, 1);
        if (chdir(home)) {
            chdir("/");
        }
    }
    execl(shell, arg0, (char *)NULL);
    fprintf(stderr, "newgrp: %s: %s\n", shell, strerror(errno));
    return 1;
}
