#include <dirent.h>
#include <ftw.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static int show(const char *path, const struct stat *st, int type,
                struct FTW *f) {
    (void)st;
    printf("%*s%s%s\n", 2 * f->level, "", path + f->base,
           type == FTW_D ? "/" : "");
    return 0;
}

static int by_name(const struct dirent **a, const struct dirent **b) {
    return strcmp((*a)->d_name, (*b)->d_name);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/etc";
    nftw(dir, show, 8, FTW_PHYS);

    struct dirent **list;
    int n = scandir(dir, &list, nullptr, by_name);
    printf("%s holds %d names, first %s, last %s\n", dir, n, list[0]->d_name,
           list[n - 1]->d_name);

    struct termios t;
    struct winsize ws;
    tcgetattr(0, &t);
    ioctl(0, TIOCGWINSZ, &ws);
    printf("fd 0 is %s, %s, %s, %dx%d\n", ttyname(0),
           t.c_lflag & ICANON ? "canonical" : "raw",
           t.c_lflag & ECHO ? "echoing" : "silent", ws.ws_col, ws.ws_row);
    struct termios raw = t;
    cfmakeraw(&raw);
    tcsetattr(0, TCSANOW, &raw);
    printf("press a key: ");
    fflush(stdout);
    unsigned char c;
    read(0, &c, 1);
    tcsetattr(0, TCSANOW, &t);
    printf("\nbyte %d\n", c);
    return 0;
}
