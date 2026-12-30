#include <err.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "number.h"

enum { I, O, C, L };

struct flag {
    const char *name;
    int which;
    tcflag_t bits, mask; // set bits within mask; mask 0 means bits alone
    int shown;           // in the default listing, when not as sane has it
};

static const struct flag flags[] = {
    {"parenb", C, PARENB, 0, 1},   {"parodd", C, PARODD, 0, 1},
    {"cs5", C, CS5, CSIZE, 1},     {"cs6", C, CS6, CSIZE, 1},
    {"cs7", C, CS7, CSIZE, 1},     {"cs8", C, CS8, CSIZE, 1},
    {"hupcl", C, HUPCL, 0, 1},     {"hup", C, HUPCL, 0, 0},
    {"cstopb", C, CSTOPB, 0, 1},   {"cread", C, CREAD, 0, 1},
    {"clocal", C, CLOCAL, 0, 1},   {"ignbrk", I, IGNBRK, 0, 1},
    {"brkint", I, BRKINT, 0, 1},   {"ignpar", I, IGNPAR, 0, 1},
    {"parmrk", I, PARMRK, 0, 1},   {"inpck", I, INPCK, 0, 1},
    {"istrip", I, ISTRIP, 0, 1},   {"inlcr", I, INLCR, 0, 1},
    {"igncr", I, IGNCR, 0, 1},     {"icrnl", I, ICRNL, 0, 1},
    {"ixon", I, IXON, 0, 1},       {"ixany", I, IXANY, 0, 1},
    {"ixoff", I, IXOFF, 0, 1},     {"imaxbel", I, IMAXBEL, 0, 1},
    {"iutf8", I, IUTF8, 0, 1},     {"opost", O, OPOST, 0, 1},
    {"onlcr", O, ONLCR, 0, 1},     {"ocrnl", O, OCRNL, 0, 1},
    {"onocr", O, ONOCR, 0, 1},     {"onlret", O, ONLRET, 0, 1},
    {"ofill", O, OFILL, 0, 1},     {"ofdel", O, OFDEL, 0, 1},
    {"cr0", O, CR0, CRDLY, 1},     {"cr1", O, CR1, CRDLY, 1},
    {"cr2", O, CR2, CRDLY, 1},     {"cr3", O, CR3, CRDLY, 1},
    {"nl0", O, NL0, NLDLY, 1},     {"nl1", O, NL1, NLDLY, 1},
    {"tab0", O, TAB0, TABDLY, 1},  {"tab1", O, TAB1, TABDLY, 1},
    {"tab2", O, TAB2, TABDLY, 1},  {"tab3", O, TAB3, TABDLY, 1},
    {"bs0", O, BS0, BSDLY, 1},     {"bs1", O, BS1, BSDLY, 1},
    {"vt0", O, VT0, VTDLY, 1},     {"vt1", O, VT1, VTDLY, 1},
    {"ff0", O, FF0, FFDLY, 1},     {"ff1", O, FF1, FFDLY, 1},
    {"isig", L, ISIG, 0, 1},       {"icanon", L, ICANON, 0, 1},
    {"iexten", L, IEXTEN, 0, 1},   {"echo", L, ECHO, 0, 1},
    {"echoe", L, ECHOE, 0, 1},     {"echok", L, ECHOK, 0, 1},
    {"echonl", L, ECHONL, 0, 1},   {"noflsh", L, NOFLSH, 0, 1},
    {"tostop", L, TOSTOP, 0, 1},   {"echoctl", L, ECHOCTL, 0, 1},
    {"echoprt", L, ECHOPRT, 0, 1}, {"echoke", L, ECHOKE, 0, 1},
};

static const struct {
    const char *name;
    int index;
} chars[] = {{"intr", VINTR},   {"quit", VQUIT},       {"erase", VERASE},
             {"kill", VKILL},   {"eof", VEOF},         {"eol", VEOL},
             {"eol2", VEOL2},   {"start", VSTART},     {"stop", VSTOP},
             {"susp", VSUSP},   {"rprnt", VREPRINT},   {"werase", VWERASE},
             {"lnext", VLNEXT}, {"discard", VDISCARD}, {"min", VMIN},
             {"time", VTIME}};

static const struct {
    speed_t s;
    long baud;
} speeds[] = {
    {B0, 0},         {B50, 50},         {B75, 75},        {B110, 110},
    {B134, 134},     {B150, 150},       {B200, 200},      {B300, 300},
    {B600, 600},     {B1200, 1200},     {B1800, 1800},    {B2400, 2400},
    {B4800, 4800},   {B9600, 9600},     {B19200, 19200},  {B38400, 38400},
    {B57600, 57600}, {B115200, 115200}, {B230400, 230400}};

static tcflag_t *field(struct termios *t, int which) {
    return which == I   ? &t->c_iflag
           : which == O ? &t->c_oflag
           : which == C ? &t->c_cflag
                        : &t->c_lflag;
}

static long baud_of(speed_t s) {
    for (size_t i = 0; i < sizeof speeds / sizeof *speeds; i++) {
        if (speeds[i].s == s) {
            return speeds[i].baud;
        }
    }
    return -1;
}

static int speed_of(const char *s, speed_t *out) {
    char *e;
    long b = strtol(s, &e, 10);
    if (*e || !*s) {
        return 0;
    }
    for (size_t i = 0; i < sizeof speeds / sizeof *speeds; i++) {
        if (speeds[i].baud == b) {
            *out = speeds[i].s;
            return 1;
        }
    }
    return 0;
}

static void char_name(cc_t c, char *out, size_t size) {
    if (c == _POSIX_VDISABLE) {
        snprintf(out, size, "<undef>");
    } else if (c == 0x7f) {
        snprintf(out, size, "^?");
    } else if (c < 0x20) {
        snprintf(out, size, "^%c", c + '@');
    } else {
        snprintf(out, size, "%c", c);
    }
}

static int char_value(const char *s, cc_t *out) {
    if (!strcmp(s, "undef") || !strcmp(s, "^-")) {
        *out = _POSIX_VDISABLE;
    } else if (s[0] == '^' && s[1] && !s[2]) {
        *out = s[1] == '?' ? 0x7f : s[1] & 0x1f;
    } else if (s[0] && !s[1]) {
        *out = s[0];
    } else {
        return 0;
    }
    return 1;
}

static void sane(struct termios *t) {
    t->c_iflag = BRKINT | ICRNL | IXON | IMAXBEL;
    t->c_oflag = OPOST | ONLCR;
    t->c_cflag = (t->c_cflag & (CBAUD | CLOCAL)) | CS8 | CREAD | HUPCL;
    t->c_lflag =
        ISIG | ICANON | IEXTEN | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE;
    static const cc_t cc[][2] = {
        {VINTR, 3},       {VQUIT, 0x1c},   {VERASE, 0x7f}, {VKILL, 0x15},
        {VEOF, 4},        {VSTART, 0x11},  {VSTOP, 0x13},  {VSUSP, 0x1a},
        {VREPRINT, 0x12}, {VWERASE, 0x17}, {VLNEXT, 0x16}, {VMIN, 1},
        {VTIME, 0}};
    for (size_t i = 0; i < sizeof cc / sizeof *cc; i++) {
        t->c_cc[cc[i][0]] = cc[i][1];
    }
    t->c_cc[VEOL] = t->c_cc[VEOL2] = _POSIX_VDISABLE;
}

static void show(const struct termios *t, int all) {
    // Print the speed, and with -a the size
    struct termios s = *t;
    sane(&s);
    long ib = baud_of(cfgetispeed(t)), ob = baud_of(cfgetospeed(t));
    ib == ob ? printf("speed %ld baud;", ob)
             : printf("ispeed %ld baud; ospeed %ld baud;", ib, ob);
    struct winsize ws;
    if (all && !ioctl(STDIN_FILENO, TIOCGWINSZ, &ws)) {
        printf(" rows %d; columns %d;", ws.ws_row, ws.ws_col);
    }
    putchar('\n');

    // Print the control characters
    int col = 0;
    for (size_t i = 0; i < sizeof chars / sizeof *chars; i++) {
        cc_t c = t->c_cc[chars[i].index];
        if (!all && c == s.c_cc[chars[i].index]) {
            continue;
        }
        char name[16], buf[40];
        if (chars[i].index == VMIN || chars[i].index == VTIME) {
            snprintf(name, sizeof name, "%d", c);
        } else {
            char_name(c, name, sizeof name);
        }
        int n = snprintf(buf, sizeof buf, "%s = %s;", chars[i].name, name);
        if (col && col + n + 1 > 72) {
            putchar('\n'), col = 0;
        }
        printf("%s%s", col ? " " : "", buf), col += n + (col ? 1 : 0);
    }
    if (col) {
        putchar('\n');
    }

    // Print the flags
    int which = -1;
    col = 0;
    for (size_t i = 0; i < sizeof flags / sizeof *flags; i++) {
        const struct flag *f = &flags[i];
        tcflag_t mask = f->mask ? f->mask : f->bits;
        if (!f->shown) {
            continue;
        }
        tcflag_t v = *field((struct termios *)t, f->which) & mask,
                 sv = *field(&s, f->which) & mask;
        if (f->mask && v != f->bits) {
            continue; // only the value set of a multi-bit field is named
        }
        if (!all && v == sv) {
            continue;
        }
        if (all && which != f->which && col) {
            putchar('\n'), col = 0;
        }
        which = f->which;
        char buf[24];
        int n = snprintf(buf, sizeof buf, "%s%s", !f->mask && !v ? "-" : "",
                         f->name);
        if (col && col + n + 1 > 72) {
            putchar('\n'), col = 0;
        }
        printf("%s%s", col ? " " : "", buf), col += n + (col ? 1 : 0);
    }
    if (col) {
        putchar('\n');
    }
}

int main(int argc, char **argv) {
    // Read -a and -g; get the settings
    struct termios t;
    int all = 0, save = 0, i = 1;
    for (; i < argc; i++) {
        if (!strcmp(argv[i], "-a")) {
            all = 1;
        } else if (!strcmp(argv[i], "-g")) {
            save = 1;
        } else if (!strcmp(argv[i], "--")) {
            i++;
            break;
        } else {
            break;
        }
    }
    if (tcgetattr(STDIN_FILENO, &t)) {
        err(1, "stdin");
    }

    // No operands: show them
    if (i == argc) {
        if (all && save) {
            errx(1, "-a and -g together");
        }
        if (save) { // i:o:c:l:cc..., which stty reads back
            printf("%x:%x:%x:%x", t.c_iflag, t.c_oflag, t.c_cflag, t.c_lflag);
            for (int k = 0; k < NCCS; k++) {
                printf(":%x", t.c_cc[k]);
            }
            putchar('\n');
        } else {
            show(&t, all);
        }
        return 0;
    }
    if (all || save) {
        errx(1, "no operands with -a or -g");
    }

    // Change them by each operand
    struct winsize ws;
    int ws_set = 0, ws_have = !ioctl(STDIN_FILENO, TIOCGWINSZ, &ws);
    for (; i < argc; i++) {
        char *op = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        int neg = op[0] == '-';
        char *nm = op + neg;
        speed_t sp;
        size_t k;

        // A flag's name, perhaps after a -
        for (k = 0;
             k < sizeof flags / sizeof *flags && strcmp(flags[k].name, nm);
             k++) {
        }
        if (k < sizeof flags / sizeof *flags) {
            const struct flag *f = &flags[k];
            tcflag_t *p = field(&t, f->which);
            if (f->mask) {
                if (neg) {
                    errx(1, "%s: may not be negated", op);
                }
                *p = (*p & ~f->mask) | f->bits;
            } else {
                *p = neg ? *p & ~f->bits : *p | f->bits;
            }
            continue;
        }

        // A control character's name, then its value
        for (k = 0;
             k < sizeof chars / sizeof *chars && strcmp(chars[k].name, op);
             k++) {
        }
        if (k < sizeof chars / sizeof *chars) {
            if (!next) {
                errx(1, "%s: a value is needed", op);
            }
            cc_t v;
            if (chars[k].index == VMIN || chars[k].index == VTIME) {
                const char *e;
                v = parse_number(next, 0, 255, &e);
                if (e) {
                    errx(1, "%s: bad value", next);
                }
            } else if (!char_value(next, &v)) {
                errx(1, "%s: bad character", next);
            }
            t.c_cc[chars[k].index] = v, i++;
            continue;
        }
        // A speed, the window's size, or a name for many flags at once
        if (!strcmp(op, "ispeed") || !strcmp(op, "ospeed") ||
            !strcmp(op, "speed")) {
            if (!next || !speed_of(next, &sp)) {
                errx(1, "%s: bad speed", next ? next : op);
            }
            if (op[0] != 'o') {
                cfsetispeed(&t, sp);
            }
            if (op[0] != 'i') {
                cfsetospeed(&t, sp);
            }
            i++;
        } else if (speed_of(op, &sp)) {
            cfsetispeed(&t, sp), cfsetospeed(&t, sp);
        } else if (!strcmp(op, "rows") || !strcmp(op, "cols") ||
                   !strcmp(op, "columns")) {
            if (!next || !ws_have) {
                errx(1, "%s: no value, or no window size here", op);
            }
            const char *e;
            unsigned short v = parse_number(next, 0, USHRT_MAX, &e);
            if (e) {
                errx(1, "%s: bad value", next);
            }
            *(op[0] == 'r' ? &ws.ws_row : &ws.ws_col) = v;
            ws_set = 1, i++;
        } else if (!strcmp(op, "size")) {
            if (!ws_have) {
                errx(1, "no window size");
            }
            printf("%d %d\n", ws.ws_row, ws.ws_col);
        } else if (!strcmp(nm, "evenp") || !strcmp(nm, "parity")) {
            t.c_cflag = neg ? (t.c_cflag & ~(PARENB | CSIZE)) | CS8
                            : (t.c_cflag & ~(PARODD | CSIZE)) | PARENB | CS7;
        } else if (!strcmp(nm, "oddp")) {
            t.c_cflag = neg ? (t.c_cflag & ~(PARENB | PARODD | CSIZE)) | CS8
                            : (t.c_cflag & ~CSIZE) | PARENB | PARODD | CS7;
        } else if (!strcmp(nm, "raw") || !strcmp(nm, "cooked")) {
            if ((nm[0] == 'r') != neg) { // raw, -cooked
                cfmakeraw(&t);
            } else { // -raw, cooked: what cfmakeraw took away
                t.c_iflag |= BRKINT | ICRNL | IXON;
                t.c_oflag |= OPOST;
                t.c_lflag |= ECHO | ICANON | ISIG | IEXTEN;
                t.c_cc[VMIN] = 1, t.c_cc[VTIME] = 0;
            }
        } else if (!strcmp(nm, "nl")) {
            if (neg) {
                t.c_iflag = (t.c_iflag & ~(INLCR | IGNCR)) | ICRNL;
                t.c_oflag = (t.c_oflag & ~(OCRNL | ONLRET)) | ONLCR;
            } else {
                t.c_iflag &= ~ICRNL, t.c_oflag &= ~ONLCR;
            }
        } else if (!strcmp(op, "ek")) {
            t.c_cc[VERASE] = 0x7f, t.c_cc[VKILL] = 0x15;
        } else if (!strcmp(op, "sane")) {
            sane(&t);
        } else if (!strcmp(nm, "tabs")) {
            t.c_oflag = (t.c_oflag & ~TABDLY) | (neg ? TAB3 : TAB0);
        } else if (strchr(op, ':')) { // what -g wrote
            unsigned v[4 + NCCS];
            int n = 0;
            for (char *s = op; n < 4 + NCCS && *s; n++) {
                char *e;
                unsigned long x = strtoul(s, &e, 16);
                if (e == s || (*e && *e != ':') ||
                    x > (n < 4 ? UINT_MAX : UCHAR_MAX)) {
                    errx(1, "%s: not what -g writes", op);
                }
                v[n] = x;
                s = *e ? e + 1 : e;
            }
            if (n < 4) {
                errx(1, "%s: not what -g writes", op);
            }
            t.c_iflag = v[0], t.c_oflag = v[1], t.c_cflag = v[2],
            t.c_lflag = v[3];
            for (int k2 = 0; k2 < NCCS && 4 + k2 < n; k2++) {
                t.c_cc[k2] = v[4 + k2];
            }
        } else {
            errx(1, "%s: no such operand", op);
        }
    }

    // Set them
    if (tcsetattr(STDIN_FILENO, TCSADRAIN, &t)) {
        err(1, "tcsetattr");
    }
    if (ws_set && ioctl(STDIN_FILENO, TIOCSWINSZ, &ws)) {
        err(1, "window size");
    }
    return 0;
}
