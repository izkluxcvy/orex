#include <err.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>
#include <wchar.h>
#include <wctype.h>

static FILE *out;
static int fd = -1; // out's

static void done(int sig) {
    (void)sig;
    write(fd, "EOF\r\n", 5);
    _exit(0);
}

static void send(const char *s, size_t n) {
    for (size_t k; n; s += k, n -= k) {
        wchar_t wc;
        mbstate_t st = {0};
        k = mbrtowc(&wc, s, n, &st);
        if (k > n || !k) { // not a character, or a NUL
            k = 1, wc = (unsigned char)*s < 32 ? *s : 0x7f;
        }
        if (wc == '\n') {
            fputs("\r\n", out);
        } else if (wc == '\a' || wc == '\t' || iswprint(wc)) {
            fwrite(s, 1, k, out);
        } else {
            fprintf(out, "^%c", wc < 32 ? (char)(wc + '@') : '?');
        }
    }
    fflush(out);
}

int main(int argc, char **argv) {
    // Find the user, and maybe the terminal
    setlocale(LC_ALL, "");
    int i = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1;
    if (argc - i < 1 || argc - i > 2) {
        fputs("usage: write user_name [terminal]\n", stderr);
        return 1;
    }
    const char *user = argv[i], *term = argc - i == 2 ? argv[i + 1] : NULL;
    if (term && !strncmp(term, "/dev/", 5)) {
        term += 5;
    }

    // Their terminal: the one named, or the one of theirs idle least that takes
    // messages.
    char path[PATH_MAX], best[PATH_MAX] = "";
    time_t newest = -1;
    struct utmpx *u;
    int logged = 0;
    setutxent();
    while ((u = getutxent())) {
        if (u->ut_type != USER_PROCESS ||
            strncmp(u->ut_user, user, sizeof u->ut_user)) {
            continue;
        }
        logged = 1;
        if (term && strncmp(u->ut_line, term, sizeof u->ut_line)) {
            continue;
        }
        struct stat st;
        snprintf(path, sizeof path, "/dev/%.*s", (int)sizeof u->ut_line,
                 u->ut_line);
        if (stat(path, &st) || !(st.st_mode & S_IWGRP)) {
            continue;
        }
        if (st.st_atime > newest) {
            newest = st.st_atime;
            snprintf(best, sizeof best, "%s", path);
        }
    }
    endutxent();
    if (!logged) {
        errx(1, "%s is not logged in", user);
    }
    if (!best[0]) {
        errx(1, "%s has messages disabled%s%s", user, term ? " on " : "",
             term ? term : "");
    }

    // Open it; no more privilege
    fd = open(best, O_WRONLY | O_NOCTTY);
    if (fd < 0 || !(out = fdopen(fd, "w"))) {
        err(1, "%s", best);
    }
    if (setgid(getgid())) {
        err(1, "setgid");
    }

    // Write the banner: who, from where, when
    struct passwd *pw = getpwuid(getuid());
    const char *me = getlogin() ? getlogin() : pw ? pw->pw_name : "?";
    const char *mine =
        NULL; // the writer's terminal, whichever of the three is one
    for (int k = 0; k <= 2 && !mine; k++) {
        mine = ttyname(k);
    }
    char host[256] = "";
    gethostname(host, sizeof host);
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char when[16];
    strftime(when, sizeof when, "%H:%M", tm);
    fprintf(out, "\r\n\aMessage from %s@%s on %s at %s ...\r\n", me, host,
            mine ? (strncmp(mine, "/dev/", 5) ? mine : mine + 5) : "?", when);
    fflush(out);

    // Send each line, made harmless
    signal(SIGINT, done);
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, stdin)) > 0) {
        send(line, n);
    }
    done(0);
}
