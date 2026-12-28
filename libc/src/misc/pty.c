#include <fcntl.h>
#include <pty.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

int openpty(int *amaster, int *aslave, char *name, const struct termios *termp,
            const struct winsize *winp) {
    // Open the master
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0) {
        return -1;
    }

    // Grant, unlock, and open the slave
    char *sn = grantpt(m) || unlockpt(m) ? NULL : ptsname(m);
    int s = sn ? open(sn, O_RDWR | O_NOCTTY) : -1;
    if (s < 0) {
        close(m);
        return -1;
    }

    // Copy out its name; set its settings and size
    if (name) {
        strcpy(name, sn); // BSD's contract: room enough
    }
    if (termp) {
        tcsetattr(s, TCSAFLUSH, termp);
    }
    if (winp) {
        ioctl(s, TIOCSWINSZ, winp);
    }

    // Return both
    *amaster = m, *aslave = s;
    return 0;
}

int login_tty(int fd) {
    setsid();
    if (ioctl(fd, TIOCSCTTY, 0) < 0) {
        return -1;
    }
    dup2(fd, 0), dup2(fd, 1), dup2(fd, 2);
    if (fd > 2) {
        close(fd);
    }
    return 0;
}

pid_t forkpty(int *amaster, char *name, const struct termios *termp,
              const struct winsize *winp) {
    // Make a pair
    int m, s;
    if (openpty(&m, &s, name, termp, winp) < 0) {
        return -1;
    }

    // Fork: the child on the slave
    pid_t pid = fork();
    if (pid < 0) {
        close(m), close(s);
        return -1;
    }
    if (pid == 0) {
        close(m);
        if (login_tty(s) < 0) {
            _exit(1);
        }
        return 0;
    }

    // The parent keeps the master
    close(s);
    *amaster = m;
    return pid;
}
