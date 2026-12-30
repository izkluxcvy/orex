#pragma once

#include <stddef.h>
#include <stdint.h>

#include <waitq.h>

struct file;
struct proc;

// Linux's kernel termios; the flag values below are Linux's too.
#define NCCS 19
struct termios {
    uint32_t c_iflag, c_oflag, c_cflag, c_lflag;
    uint8_t c_line;
    uint8_t c_cc[NCCS];
};

struct winsize {
    uint16_t ws_row, ws_col, ws_xpixel, ws_ypixel;
};

#define TTY_BUF_SIZE  4096 // readable input
#define TTY_LINE_MAX  256  // a canonical line being edited
#define TTY_READY_MAX 64   // canonical lines waiting to be read

struct tty {
    struct termios termios;
    struct winsize window_size;
    int session;         // the one it controls, or 0
    int foreground_pgid; // the foreground process group

    char line[TTY_LINE_MAX]; // ICANON: being edited
    size_t line_len;
    char input[TTY_BUF_SIZE]; // readable
    size_t input_head, input_len;
    size_t ready_lens[TTY_READY_MAX]; // ICANON: each waiting line's length
    size_t ready_head, ready_count;
    bool next_is_literal; // the next byte is literal (VLNEXT)
    bool output_stopped;  // VSTOP
    bool hung_up;

    struct waitq readers, writers;

    // Output after OPOST; accepts what it can and says how much.
    size_t (*output)(struct tty *tty, const char *text, size_t len);
    void *priv;
    int index; // pts number
};

// /dev/console: the screen's, unless console=ttyS0
struct tty *tty_get_console();
struct tty *tty_get_fb(); // /dev/tty0, the screen and keyboard
void tty_select_console(const char *name);
struct tty *tty_get_serial(); // /dev/ttyS0, or null
void tty_init(struct tty *tty,
              size_t (*output)(struct tty *, const char *, size_t));

void tty_input(struct tty *tty, char byte); // as if typed; sched_lock not held
void tty_input_locked(struct tty *tty, char byte);
long tty_read(struct tty *tty, void *buf, size_t size, bool nonblock);
long tty_write(struct tty *tty, const void *buf, size_t size, bool nonblock);
long tty_ioctl(struct tty *tty, struct file *file, unsigned long request,
               void *arg);
int tty_poll_locked(struct tty *tty);     // POLLIN and POLLHUP
void tty_hang_up_locked(struct tty *tty); // the other end or the line is gone

// A session leader with no terminal opening one takes it (unless O_NOCTTY).
void tty_finish_open(struct tty *tty, int flags);

// sched_lock held: the session leader proc is gone.
void tty_end_session_locked(struct proc *proc);

#define TCGETS     0x5401
#define TCSETS     0x5402
#define TCSETSW    0x5403
#define TCSETSF    0x5404
#define TCSBRK     0x5409
#define TCXONC     0x540a
#define TCFLSH     0x540b
#define TIOCSCTTY  0x540e
#define TIOCGPGRP  0x540f
#define TIOCSPGRP  0x5410
#define TIOCGWINSZ 0x5413
#define TIOCSWINSZ 0x5414
#define FIONREAD   0x541b
#define TIOCNOTTY  0x5422
#define TIOCGSID   0x5429
#define TIOCGPTN   0x80045430
#define TIOCSPTLCK 0x40045431

// TCXONC's argument: hold the output or let it go on; send STOP or START.
#define TCOOFF 0
#define TCOON  1
#define TCIOFF 2
#define TCION  3
// TCFLSH's: what to throw away.
#define TCIFLUSH  0
#define TCOFLUSH  1
#define TCIOFLUSH 2

// c_iflag
#define IGNBRK 0000001
#define BRKINT 0000002
#define ISTRIP 0000040
#define INLCR  0000100
#define IGNCR  0000200
#define ICRNL  0000400
#define IXON   0002000
#define IXANY  0004000
// c_oflag
#define OPOST  0000001
#define ONLCR  0000004
#define OCRNL  0000010
#define ONOCR  0000020
#define ONLRET 0000040
// c_cflag
#define B38400 0000017
#define CS8    0000060
#define CREAD  0000200
#define HUPCL  0002000
// c_lflag
#define ISIG    0000001
#define ICANON  0000002
#define ECHO    0000010
#define ECHOE   0000020
#define ECHOK   0000040
#define ECHONL  0000100
#define NOFLSH  0000200
#define TOSTOP  0000400
#define ECHOCTL 0001000
#define ECHOKE  0004000
#define IEXTEN  0100000
// c_cc
#define VINTR    0
#define VQUIT    1
#define VERASE   2
#define VKILL    3
#define VEOF     4
#define VTIME    5
#define VMIN     6
#define VSTART   8
#define VSTOP    9
#define VSUSP    10
#define VEOL     11
#define VREPRINT 12
#define VWERASE  14
#define VLNEXT   15
#define VEOL2    16
