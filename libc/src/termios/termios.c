#include <errno.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include <syscall.h>

int ioctl(int fd, unsigned long req, ...) {
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    return (int)__check_syscall(
        __syscall3(SYS_ioctl, fd, (long)req, (long)arg));
}

int tcgetattr(int fd, struct termios *t) { return ioctl(fd, TCGETS, t); }

int tcsetattr(int fd, int action, const struct termios *t) {
    if (action < TCSANOW || action > TCSAFLUSH) {
        errno = EINVAL;
        return -1;
    }
    return ioctl(fd, TCSETS + (unsigned long)action, t);
}

int tcdrain(int fd) { return ioctl(fd, TCSBRK, (void *)1); }

int tcsendbreak(int fd, int duration) {
    (void)duration;
    return ioctl(fd, TCSBRK, (void *)0);
}
int tcflow(int fd, int action) {
    return ioctl(fd, TCXONC, (void *)(long)action);
}

int tcflush(int fd, int queue) {
    return ioctl(fd, TCFLSH, (void *)(long)queue);
}

pid_t tcgetsid(int fd) {
    pid_t sid;
    return ioctl(fd, TIOCGSID, &sid) ? -1 : sid;
}

pid_t tcgetpgrp(int fd) {
    pid_t pgrp;
    return ioctl(fd, TIOCGPGRP, &pgrp) ? -1 : pgrp;
}

int tcsetpgrp(int fd, pid_t pgrp) { return ioctl(fd, TIOCSPGRP, &pgrp); }

int tcgetwinsize(int fd, struct winsize *ws) {
    return ioctl(fd, TIOCGWINSZ, ws);
}

int tcsetwinsize(int fd, const struct winsize *ws) {
    return ioctl(fd, TIOCSWINSZ, ws);
}

speed_t cfgetospeed(const struct termios *t) { return t->c_cflag & CBAUD; }
speed_t cfgetispeed(const struct termios *t) { return cfgetospeed(t); }

int cfsetospeed(struct termios *t, speed_t speed) {
    if (speed & ~(speed_t)CBAUD) {
        errno = EINVAL;
        return -1;
    }
    t->c_cflag = (t->c_cflag & ~(tcflag_t)CBAUD) | speed;
    return 0;
}

int cfsetispeed(struct termios *t, speed_t speed) {
    return speed ? cfsetospeed(t, speed) : 0;
}

void cfmakeraw(struct termios *t) {
    t->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR |
                              IGNCR | ICRNL | IXON);
    t->c_oflag &= ~(tcflag_t)OPOST;
    t->c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t->c_cflag &= ~(tcflag_t)(CSIZE | PARENB);
    t->c_cflag |= CS8;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}
