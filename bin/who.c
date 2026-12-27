#include <err.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

static bool opt_T, opt_u, opt_H, only_me;
static bool want[16];

static void line(const struct utmpx *u) {
    // Find terminal
    char when[32], idle[8] = " .", path[PATH_MAX];
    time_t t = u->ut_tv.tv_sec;
    struct tm *tm = localtime(&t);
    char state = '?';
    struct stat st;
    snprintf(path, sizeof(path), "/dev/%s", u->ut_line);
    if (u->ut_line[0] && !stat(path, &st)) {
        state = st.st_mode & S_IWGRP ? '+' : '-';
        time_t now = time(nullptr);
        time_t age = now - st.st_atime;
        if (age >= 86400) {
            strcpy(idle, "old");
        } else if (age >= 60) {
            snprintf(idle, sizeof(idle), "%02d:%02d", (int)(age / 3600),
                     (int)(age / 60 % 60));
        }
    }

    // Print line
    strftime(when, sizeof(when), "%b %e %H:%M", tm);
    const char *name = u->ut_type == BOOT_TIME ? "reboot" : u->ut_user;
    printf("%-8.32s", name);
    if (opt_T) {
        printf(" %c", state);
    }
    printf(" %-12.32s %s", u->ut_type == BOOT_TIME ? "~" : u->ut_line, when);
    if (opt_u) {
        printf(" %5s %6d", idle, (int)u->ut_pid);
    }
    putchar('\n');
}

int main(int argc, char *argv[]) {
    // Parse options
    int c;
    bool any = false;
    if (argc == 3 && !strcmp(argv[1], "am") &&
        (!strcmp(argv[2], "i") || !strcmp(argv[2], "I"))) {
        only_me = true;
        argc = 1;
    }
    while ((c = getopt(argc, argv, "mTuabdHlprtq")) != -1) {
        switch (c) {
        case 'm':
            only_me = true;
            break;
        case 'T':
            opt_T = true;
            break;
        case 'u':
            opt_u = true;
            break;
        case 'H':
            opt_H = true;
            break;
        case 'a':
            opt_T = opt_u = true;
            want[BOOT_TIME] = want[DEAD_PROCESS] = want[LOGIN_PROCESS] =
                want[INIT_PROCESS] = true;
            want[USER_PROCESS] = want[NEW_TIME] = want[OLD_TIME] = any = true;
            break;
        case 'b':
            want[BOOT_TIME] = any = true;
            break;
        case 'd':
            want[DEAD_PROCESS] = any = true;
            break;
        case 'l':
            want[LOGIN_PROCESS] = any = true;
            break;
        case 'p':
            want[INIT_PROCESS] = any = true;
            break;
        case 't':
            want[NEW_TIME] = want[OLD_TIME] = any = true;
            break;
        case 'r':
            break;
        default:
            fputs("usage: who [-mTu] [-abdHlprt] [file]\n", stderr);
            return 1;
        }
    }
    if (!any) {
        want[USER_PROCESS] = true;
    }

    // Read records
    FILE *f = nullptr;
    if (optind < argc && !(f = fopen(argv[optind], "r"))) {
        err(1, "%s", argv[optind]);
    }
    const char *me = nullptr;
    if (only_me) {
        me = ttyname(STDIN_FILENO);
        if (me && !strncmp(me, "/dev/", 5)) {
            me += 5;
        }
    }
    if (opt_H) {
        printf("%-8s%s %-12s %-12s%s\n", "NAME", opt_T ? "  " : "", "LINE",
               "TIME", opt_u ? "  IDLE    PID" : "");
    }

    // Print records
    setutxent();
    struct utmpx *u, rec;
    while ((u = f ? (fread(&rec, sizeof(rec), 1, f) == 1 ? &rec : nullptr)
                  : getutxent())) {
        if (u->ut_type < 0 || u->ut_type >= 16 || !want[u->ut_type]) {
            continue;
        }
        if (me && strncmp(u->ut_line, me, sizeof(u->ut_line))) {
            continue;
        }
        line(u);
    }
    endutxent();
    return 0;
}
