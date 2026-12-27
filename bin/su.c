#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <shadow.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *hash_of(const struct passwd *pw) {
    if (!strcmp(pw->pw_passwd, "x")) {
        struct spwd *sp = getspnam(pw->pw_name);
        return sp ? sp->sp_pwdp : "*";
    }
    return pw->pw_passwd;
}

static bool in_wheel(const char *name) {
    struct group *g = getgrnam("wheel");
    if (!g) {
        return true;
    }
    for (char **m = g->gr_mem; *m; m++) {
        if (!strcmp(*m, name)) {
            return true;
        }
    }
    struct passwd *pw = getpwnam(name);
    return pw && pw->pw_gid == g->gr_gid;
}

int main(int argc, char *argv[]) {
    // Read options and name
    bool login = false;
    const char *cmd = nullptr, *name = nullptr;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-") || !strcmp(argv[i], "-l") ||
            !strcmp(argv[i], "--login")) {
            login = true;
        } else if (!strcmp(argv[i], "-c") && i + 1 < argc) {
            cmd = argv[++i];
        } else if (argv[i][0] != '-' && !name) {
            name = argv[i];
        } else {
            fprintf(stderr, "usage: su [-] [-c command] [user]\n");
            return 2;
        }
    }
    if (!name) {
        name = "root";
    }

    // Find user
    struct passwd *pw = getpwnam(name);
    if (!pw) {
        fprintf(stderr, "su: %s: no such user\n", name);
        return 1;
    }
    char user[64], home[1024], shell[256], h[256];
    snprintf(user, sizeof(user), "%s", pw->pw_name);
    snprintf(home, sizeof(home), "%s", pw->pw_dir);
    snprintf(shell, sizeof(shell), "%s",
             pw->pw_shell && *pw->pw_shell ? pw->pw_shell : "/bin/sh");
    snprintf(h, sizeof(h), "%s", hash_of(pw));
    uid_t uid = pw->pw_uid;
    gid_t gid = pw->pw_gid;

    // Ask for password
    uid_t me = getuid();
    if (me != 0) {
        struct passwd *self = getpwuid(me);
        char mine[64];
        snprintf(mine, sizeof(mine), "%s", self ? self->pw_name : "");
        if (uid == 0 && (!self || !in_wheel(mine))) {
            fprintf(stderr, "su: only the wheel group may become root\n");
            return 1;
        }
        if (h[0]) {
            const char *typed = getpass("Password: ");
            const char *c =
                typed && h[0] != '*' && h[0] != '!' ? crypt(typed, h) : nullptr;
            if (!c || strcmp(c, h)) {
                sleep(2);
                fprintf(stderr, "su: authentication failure\n");
                return 1;
            }
        }
    }
    if (initgroups(user, gid) != 0 || setgid(gid) != 0 || setuid(uid) != 0) {
        perror("su");
        return 1;
    }

    // Set environment
    if (login) {
        const char *term = getenv("TERM");
        char t[64];
        snprintf(t, sizeof(t), "%s", term ? term : "");
        clearenv();
        if (t[0]) {
            setenv("TERM", t, 1);
        }
        setenv("PATH", "/bin:/usr/bin:/usr/local/bin", 1);
        if (chdir(home) != 0) {
            fprintf(stderr, "su: %s: %s\n", home, strerror(errno));
        }
    }
    setenv("HOME", home, 1);
    setenv("SHELL", shell, 1);
    setenv("USER", user, 1);
    setenv("LOGNAME", user, 1);

    // Run shell
    const char *base = strrchr(shell, '/') ? strrchr(shell, '/') + 1 : shell;
    char arg0[64];
    snprintf(arg0, sizeof(arg0), "%s%s", login ? "-" : "", base);
    if (cmd) {
        execl(shell, arg0, "-c", cmd, (char *)nullptr);
    } else {
        execl(shell, arg0, (char *)nullptr);
    }
    fprintf(stderr, "su: %s: %s\n", shell, strerror(errno));
    return 1;
}
