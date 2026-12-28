#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

#define TRIES 3

static const char *hash_of(const struct passwd *pw) {
    if (!strcmp(pw->pw_passwd, "x")) {
        struct spwd *sp = getspnam(pw->pw_name);
        return sp ? sp->sp_pwdp : "*";
    }
    return pw->pw_passwd;
}

static bool password_ok(const struct passwd *pw, const char *typed) {
    const char *h = hash_of(pw);
    if (!*h) {
        return true;
    }
    if (h[0] == '*' || h[0] == '!') {
        return false;
    }
    const char *c = crypt(typed, h);
    return c && !strcmp(c, h);
}

static void record(const struct passwd *pw) {
    // Find terminal
    const char *tty = ttyname(0);
    if (!tty) {
        return;
    }

    // Record login
    const char *line = strncmp(tty, "/dev/", 5) ? tty : tty + 5;
    struct utmpx u = {.ut_type = USER_PROCESS, .ut_pid = getpid()};
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    u.ut_tv.tv_sec = now.tv_sec;
    u.ut_tv.tv_usec = now.tv_nsec / 1000;
    strncpy(u.ut_line, line, sizeof(u.ut_line) - 1);
    strncpy(u.ut_id, line + (strlen(line) > 4 ? strlen(line) - 4 : 0),
            sizeof(u.ut_id));
    strncpy(u.ut_user, pw->pw_name, sizeof(u.ut_user) - 1);
    setutxent();
    pututxline(&u);
    endutxent();
}

static void motd(const struct passwd *pw) {
    char hush[4096];
    snprintf(hush, sizeof(hush), "%s/.hushlogin", pw->pw_dir);
    if (access(hush, F_OK) == 0) {
        return;
    }
    FILE *f = fopen("/etc/motd", "r");
    if (f) {
        char buf[512];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            fwrite(buf, 1, n, stdout);
        }
        fclose(f);
    }
}

static void own_terminal(uid_t uid, mode_t mode) {
    struct group *tty = getgrnam("tty");
    if (fchown(STDIN_FILENO, uid, tty ? tty->gr_gid : (gid_t)-1) == 0) {
        fchmod(STDIN_FILENO, mode);
    }
}

[[noreturn]] static void start(const struct passwd *pw, bool keep_env) {
    own_terminal(pw->pw_uid, 0620);

    // Become the user
    if (initgroups(pw->pw_name, pw->pw_gid) != 0 || setgid(pw->pw_gid) != 0 ||
        setuid(pw->pw_uid) != 0) {
        perror("login: cannot become the user");
        exit(1);
    }

    // Make clean environment
    const char *term = getenv("TERM");
    char termbuf[64];
    snprintf(termbuf, sizeof(termbuf), "%s", term ? term : "");
    if (!keep_env) {
        clearenv();
        if (termbuf[0]) {
            setenv("TERM", termbuf, 1);
        }
    }
    const char *shell =
        pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh";
    setenv("HOME", pw->pw_dir, 1);
    setenv("USER", pw->pw_name, 1);
    setenv("LOGNAME", pw->pw_name, 1);
    setenv("SHELL", shell, 1);
    setenv("PATH", "/bin:/usr/bin:/usr/local/bin", 0);

    // Change to home directory
    if (chdir(pw->pw_dir) != 0) {
        printf("No home directory %s; starting in /\n", pw->pw_dir);
        chdir("/");
        setenv("HOME", "/", 1);
    }

    // Show message of the day
    motd(pw);
    fflush(stdout);

    // Run shell
    const char *base = strrchr(shell, '/') ? strrchr(shell, '/') + 1 : shell;
    char arg0[64];
    snprintf(arg0, sizeof(arg0), "-%s", base);
    execl(shell, arg0, (char *)nullptr);
    fprintf(stderr, "login: %s: %s\n", shell, strerror(errno));
    exit(1);
}

int main(int argc, char *argv[]) {
    // Parse options
    bool keep_env = false;
    int c;
    const char *forced = nullptr;
    while ((c = getopt(argc, argv, "pf:")) != -1) {
        switch (c) {
        case 'p':
            keep_env = true;
            break;
        case 'f':
            forced = optarg;
            break;
        default:
            fprintf(stderr, "usage: login [-p] [-f user] [user]\n");
            return 2;
        }
    }
    if (geteuid() != 0) {
        fprintf(stderr, "login: must be root\n");
        return 1;
    }
    if (forced) {
        if (getuid() != 0) {
            fprintf(stderr, "login: -f is root only\n");
            return 1;
        }
        struct passwd *pw = getpwnam(forced);
        if (!pw) {
            fprintf(stderr, "login: %s: no such user\n", forced);
            return 1;
        }
        record(pw);
        start(pw, keep_env);
    }

    own_terminal(0, 0600);

    // Read username
    char name[64] = "";
    if (optind < argc) {
        snprintf(name, sizeof(name), "%s", argv[optind]);
    }
    for (int i = 0; i < TRIES; i++) {
        while (!name[0]) {
            printf("login: ");
            fflush(stdout);
            if (!fgets(name, sizeof(name), stdin)) {
                return 1;
            }
            name[strcspn(name, "\n")] = 0;
        }
        struct passwd *pw = getpwnam(name);
        const char *hash = pw ? hash_of(pw) : "*";
        const char *typed = *hash ? getpass("Password: ") : "";
        if (pw && typed && password_ok(pw, typed)) {
            record(pw);
            start(pw, keep_env);
        }
        sleep(2);
        printf("Login incorrect\n");
        name[0] = 0;
    }
    return 1;
}
