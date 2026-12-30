#include <stddef.h>
#include <stdint.h>

#include <cred.h>
#include <errno.h>
#include <ktime.h>
#include <printf.h>
#include <proc.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <tty.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

// The line discipline, for the console and every pty alike. Everything
// is under sched_lock; user memory is copied with it dropped.

#define CTRL(c) ((c) & 0x1f)

static struct tty screen_tty;

static void wake(struct waitq *wait_queue) {
    waitq_wakeup_all(wait_queue);
    poll_wakeup();
}

void console_get_size(int *rows, int *cols);

void serial_putc(char c);

// On the serial line too, until someone logs in there instead.
static size_t console_output(struct tty *tty, const char *text, size_t len) {
    (void)tty;
    struct tty *serial = tty_get_serial();
    if (serial && serial->session) {
        printf_write_raw_except(serial_putc, text, len);
    } else {
        printf_write_raw(text, len);
    }
    return len;
}

void tty_init(struct tty *tty,
              size_t (*output)(struct tty *, const char *, size_t)) {
    *tty = (struct tty){
        .termios = {.c_iflag = ICRNL | IXON,
                    .c_oflag = OPOST | ONLCR,
                    .c_cflag = B38400 | CS8 | CREAD | HUPCL,
                    .c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL |
                               ECHOKE | IEXTEN,
                    .c_cc = {[VINTR] = CTRL('C'),
                             [VQUIT] = CTRL('\\'),
                             [VERASE] = 0x7f,
                             [VKILL] = CTRL('U'),
                             [VEOF] = CTRL('D'),
                             [VMIN] = 1,
                             [VSTART] = CTRL('Q'),
                             [VSTOP] = CTRL('S'),
                             [VSUSP] = CTRL('Z'),
                             [VREPRINT] = CTRL('R'),
                             [VWERASE] = CTRL('W'),
                             [VLNEXT] = CTRL('V')}},
        .window_size = {.ws_row = 24, .ws_col = 80},
        .output = output,
    };
    waitq_init(&tty->readers);
    waitq_init(&tty->writers);
}

static bool is_console_serial; // console=ttyS0 was given

void tty_select_console(const char *name) {
    is_console_serial =
        name[0] == 't' && name[1] == 't' && name[2] == 'y' && name[3] == 'S';
}

struct tty *tty_get_console() {
    return is_console_serial && tty_get_serial() ? tty_get_serial()
                                                 : tty_get_fb();
}

struct tty *tty_get_fb() {
    if (!screen_tty.output) {
        tty_init(&screen_tty, console_output);
        int rows, cols;
        console_get_size(&rows, &cols);
        if (rows && cols) { // else a serial line's usual 24x80
            screen_tty.window_size =
                (struct winsize){.ws_row = rows, .ws_col = cols};
        }
    }
    return &screen_tty;
}

// --- output ------------------------------------------------------------------

// OPOST's work on one byte; how many bytes it became.
static size_t process_output(struct tty *tty, char byte, char out[2]) {
    uint32_t oflag = tty->termios.c_oflag;
    if (!(oflag & OPOST)) {
        out[0] = byte;
        return 1;
    }
    if (byte == '\n' && (oflag & ONLCR)) {
        out[0] = '\r', out[1] = '\n';
        return 2;
    }
    if (byte == '\r' && (oflag & OCRNL)) {
        out[0] = '\n';
        return 1;
    }
    out[0] = byte;
    return 1;
}

// Echo never blocks; what does not fit is dropped.
static void echo(struct tty *tty, const char *text, size_t len) {
    for (size_t i = 0; i < len; i++) {
        char processed[2];
        size_t count = process_output(tty, text[i], processed);
        tty->output(tty, processed, count);
    }
}

static bool is_control(unsigned char byte) {
    return byte < ' ' || byte == 0x7f;
}

static void echo_char(struct tty *tty, unsigned char byte) {
    if (!(tty->termios.c_lflag & ECHO)) {
        return;
    }
    if ((tty->termios.c_lflag & ECHOCTL) && is_control(byte) && byte != '\t' &&
        byte != '\n') {
        char pair[2] = {'^', byte == 0x7f ? '?' : byte + '@'};
        echo(tty, pair, 2);
    } else {
        echo(tty, (const char *)&byte, 1);
    }
}

// --- input -------------------------------------------------------------------

static bool is_special_char(struct tty *tty, int index, unsigned char byte) {
    // 0 is _POSIX_VDISABLE
    return tty->termios.c_cc[index] && tty->termios.c_cc[index] == byte;
}

static void add_input(struct tty *tty, char byte) {
    if (tty->input_len < TTY_BUF_SIZE) {
        tty->input[(tty->input_head + tty->input_len++) % TTY_BUF_SIZE] = byte;
    }
}

static void flush_input(struct tty *tty) {
    tty->line_len = tty->input_len = tty->ready_count = 0;
    wake(&tty->writers); // room for a pty master's writes
}

// A canonical line becomes readable; an empty one is an EOF.
static void commit_line(struct tty *tty) {
    size_t count = 0;
    for (; count < tty->line_len && tty->input_len < TTY_BUF_SIZE; count++) {
        add_input(tty, tty->line[count]);
    }
    tty->line_len = 0;
    if (tty->ready_count < TTY_READY_MAX) {
        tty->ready_lens[(tty->ready_head + tty->ready_count++) %
                        TTY_READY_MAX] = count;
    } else { // no place for its length: it reads as part of the line before
        tty->ready_lens[(tty->ready_head + TTY_READY_MAX - 1) %
                        TTY_READY_MAX] += count;
    }
    wake(&tty->readers);
}

static void erase_char(struct tty *tty) {
    if (!tty->line_len) {
        return;
    }
    unsigned char erased = tty->line[--tty->line_len];
    if ((tty->termios.c_lflag & ECHO) && (tty->termios.c_lflag & ECHOE)) {
        int width = (tty->termios.c_lflag & ECHOCTL) && is_control(erased) &&
                            erased != '\t'
                        ? 2
                        : 1;
        for (int i = 0; i < width; i++) {
            echo(tty, "\b \b", 3);
        }
    }
}

static void signal_foreground(struct tty *tty, int sig) {
    if (tty->foreground_pgid &&
        (sig != SIGTSTP || !is_pgrp_orphaned_locked(tty->foreground_pgid))) {
        signal_send_group_locked(tty->foreground_pgid, sig);
    }
}

// CR and NL as c_iflag has them; false for a byte to drop.
static bool map_newline(uint32_t iflag, unsigned char *c) {
    if (*c == '\r') {
        if (iflag & IGNCR) {
            return false;
        }
        if (iflag & ICRNL) {
            *c = '\n';
        }
    } else if (*c == '\n' && (iflag & INLCR)) {
        *c = '\r';
    }
    return true;
}

// ^C, ^\ and ^Z; true if c was one of them.
static bool handle_signal_char(struct tty *tty, unsigned char c) {
    int sig = is_special_char(tty, VINTR, c)   ? SIGINT
              : is_special_char(tty, VQUIT, c) ? SIGQUIT
              : is_special_char(tty, VSUSP, c) ? SIGTSTP
                                               : 0;
    if (!sig) {
        return false;
    }
    if (!(tty->termios.c_lflag & NOFLSH)) {
        flush_input(tty);
    }
    echo_char(tty, c);
    if (tty->termios.c_lflag & ECHO) {
        echo(tty, "\n", 1);
    }
    signal_foreground(tty, sig);
    return true;
}

static void resume_output(struct tty *tty) {
    tty->output_stopped = false;
    wake(&tty->writers);
}

// ^S and ^Q; true if c was one of them.
static bool handle_flow_char(struct tty *tty, unsigned char c) {
    if (tty->termios.c_iflag & IXON) {
        if (is_special_char(tty, VSTOP, c)) {
            tty->output_stopped = true;
            return true;
        }
        if (is_special_char(tty, VSTART, c)) {
            resume_output(tty);
            return true;
        }
    }
    if ((tty->termios.c_iflag & IXANY) && tty->output_stopped) {
        resume_output(tty);
    }
    return false;
}

// The spaces at the end of the line, then the word before them.
static void erase_word(struct tty *tty) {
    while (tty->line_len && tty->line[tty->line_len - 1] == ' ') {
        erase_char(tty);
    }
    while (tty->line_len && tty->line[tty->line_len - 1] != ' ') {
        erase_char(tty);
    }
}

static void erase_line(struct tty *tty, unsigned char c) {
    uint32_t lflag = tty->termios.c_lflag;
    if ((lflag & ECHOE) && (lflag & ECHOKE)) {
        while (tty->line_len) {
            erase_char(tty);
        }
        return;
    }
    tty->line_len = 0;
    echo_char(tty, c);
    if (lflag & ECHOK) {
        echo(tty, "\n", 1);
    }
}

// Canonical mode's own characters; false if c is only one to add to the line.
static bool edit_line(struct tty *tty, unsigned char c) {
    uint32_t lflag = tty->termios.c_lflag;

    // Erase: a character, a word, or the line
    if (is_special_char(tty, VERASE, c)) {
        erase_char(tty);
        return true;
    }
    if ((lflag & IEXTEN) && is_special_char(tty, VWERASE, c)) {
        erase_word(tty);
        return true;
    }
    if (is_special_char(tty, VKILL, c)) {
        erase_line(tty, c);
        return true;
    }

    // Show the line again
    if ((lflag & IEXTEN) && is_special_char(tty, VREPRINT, c)) {
        echo_char(tty, c);
        echo(tty, "\n", 1);
        echo(tty, tty->line, tty->line_len);
        return true;
    }

    // End the line: ^D adds nothing to it, a newline itself
    if (is_special_char(tty, VEOF, c)) {
        commit_line(tty);
        return true;
    }
    if (c == '\n' || is_special_char(tty, VEOL, c) ||
        is_special_char(tty, VEOL2, c)) {
        if (tty->line_len < TTY_LINE_MAX) {
            tty->line[tty->line_len++] = c;
        }
        if ((lflag & ECHO) || (c == '\n' && (lflag & ECHONL))) {
            echo(tty, (const char *)&c, 1);
        }
        commit_line(tty);
        return true;
    }
    return false;
}

// A plain character: to the line being edited, or straight to the readers.
static void add_char(struct tty *tty, unsigned char c) {
    if (tty->termios.c_lflag & ICANON) {
        if (tty->line_len < TTY_LINE_MAX - 1) { // room left for the newline
            tty->line[tty->line_len++] = c;
            echo_char(tty, c);
        }
        return;
    }
    add_input(tty, c);
    echo_char(tty, c);
    wake(&tty->readers);
}

void tty_input_locked(struct tty *tty, char byte) {
    unsigned char c = byte;
    uint32_t lflag = tty->termios.c_lflag;
    if (tty->termios.c_iflag & ISTRIP) {
        c &= 0x7f;
    }

    // After ^V, whatever comes is just a character
    if (tty->next_is_literal) {
        tty->next_is_literal = false;
        add_char(tty, c);
        return;
    }

    // See whether it means something special
    if (!map_newline(tty->termios.c_iflag, &c)) {
        return;
    }
    if ((lflag & ISIG) && handle_signal_char(tty, c)) {
        return;
    }
    if (handle_flow_char(tty, c)) {
        return;
    }
    if ((lflag & IEXTEN) && is_special_char(tty, VLNEXT, c)) {
        tty->next_is_literal = true;
        return;
    }
    if ((lflag & ICANON) && edit_line(tty, c)) {
        return;
    }

    // It does not: keep it
    add_char(tty, c);
}

void tty_input(struct tty *tty, char byte) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    tty_input_locked(tty, byte);
    spin_unlock_irqrestore(&sched_lock, flags);
}

// --- job control -------------------------------------------------------------

// From the background of the terminal's own session: SIGTTIN or SIGTTOU
// to the caller's group, which stops it; the call is then made again.
static long check_background(struct tty *tty, int sig) {
    struct proc *proc = curproc();
    if (proc->ctty != tty || !tty->foreground_pgid ||
        proc->pgid == tty->foreground_pgid) {
        return 0;
    }
    if (signal_is_ignored_or_blocked(proc, sig)) {
        return sig == SIGTTIN ? -EIO : 0; // a write goes ahead then
    }
    if (is_pgrp_orphaned_locked(proc->pgid)) {
        return -EIO; // nobody would ever continue it
    }
    signal_send_group_locked(proc->pgid, sig);
    return -ERESTARTSYS;
}

static void acquire_terminal(struct tty *tty, struct proc *proc) {
    tty->session = proc->sid;
    tty->foreground_pgid = proc->pgid;
    proc->ctty = tty;
}

void tty_finish_open(struct tty *tty, int flags) {
    struct proc *proc = curproc();
    uint64_t lock_flags = spin_lock_irqsave(&sched_lock);
    if (!(flags & O_NOCTTY) && proc->sid == proc->pid && !proc->ctty &&
        !tty->session && !tty->hung_up) {
        acquire_terminal(tty, proc);
    }
    spin_unlock_irqrestore(&sched_lock, lock_flags);
}

// The session loses its terminal; its foreground hears of it.
static void release_terminal(struct tty *tty) {
    if (tty->foreground_pgid) {
        signal_send_group_locked(tty->foreground_pgid, SIGHUP);
        signal_send_group_locked(tty->foreground_pgid, SIGCONT);
    }
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->ctty == tty) {
            proc->ctty = nullptr;
        }
    }
    tty->session = tty->foreground_pgid = 0;
}

void tty_end_session_locked(struct proc *proc) {
    if (proc->ctty && proc->ctty->session == proc->sid) {
        release_terminal(proc->ctty);
    }
}

void tty_hang_up_locked(struct tty *tty) {
    tty->hung_up = true;
    if (tty->session) {
        struct proc *leader = proc_find_locked(tty->session);
        if (leader) {
            signal_send_locked(leader, SIGHUP);
        }
        release_terminal(tty);
    }
    wake(&tty->readers);
    wake(&tty->writers);
}

// --- read and write ----------------------------------------------------------

static size_t take_input(struct tty *tty, char *out, size_t size) {
    size_t count = 0;
    for (; count < size && tty->input_len; count++) {
        out[count] = tty->input[tty->input_head];
        tty->input_head = (tty->input_head + 1) % TTY_BUF_SIZE;
        tty->input_len--;
    }
    return count;
}

// The next canonical line, or as much of it as fits.
static size_t take_line(struct tty *tty, char *out, size_t size) {
    size_t *len = &tty->ready_lens[tty->ready_head];
    size_t got = take_input(tty, out, size < *len ? size : *len);
    *len -= got;
    if (!*len) { // done with it; an empty one was an EOF
        tty->ready_head = (tty->ready_head + 1) % TTY_READY_MAX;
        tty->ready_count--;
    }
    return got;
}

#define WAIT_HUNG_UP   1
#define WAIT_TIMED_OUT 2

// Waits for input: 0 to look again, one of the above, or an error.
static long wait_for_input(struct tty *tty, bool nonblock, uint64_t deadline) {
    if (tty->hung_up) {
        return WAIT_HUNG_UP;
    }
    if (nonblock) {
        return -EAGAIN;
    }
    int err = deadline ? sleep_until(&tty->readers, deadline)
                       : waitq_sleep_intr(&tty->readers);
    return err == -EINTR       ? -ERESTARTSYS
           : err == -ETIMEDOUT ? WAIT_TIMED_OUT
                               : 0;
}

#define VTIME_NS 100'000'000ull // VTIME counts in tenths of a second

// Without ICANON, VMIN and VTIME say when a read is done, in POSIX's four
// cases: MIN bytes, or TIME for the first, or between bytes once one has come,
// or at once.
static bool has_enough_input(struct tty *tty, size_t size) {
    size_t min = tty->termios.c_cc[VMIN];
    if (!min) {
        return tty->input_len || !tty->termios.c_cc[VTIME];
    }
    return tty->input_len >= (min < size ? min : size);
}

// 0 for a wait without an end.
static uint64_t get_read_deadline(struct tty *tty) {
    uint64_t timeout = tty->termios.c_cc[VTIME] * VTIME_NS;
    bool counts = !tty->termios.c_cc[VMIN] || tty->input_len;
    return timeout && counts ? time_get_mono() + timeout : 0;
}

long tty_read(struct tty *tty, void *user_buf, size_t size, bool nonblock) {
    char buf[TTY_BUF_SIZE];
    if (size > sizeof(buf)) {
        size = sizeof(buf);
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    long err = 0;
    size_t got = 0;

    // A background job may not read, now or after a wait
    while ((err = check_background(tty, SIGTTIN)) == 0) {
        // Take what is there, once it is enough
        bool is_canonical = tty->termios.c_lflag & ICANON;
        if (is_canonical && tty->ready_count) {
            got = take_line(tty, buf, size);
            break;
        }
        if (!is_canonical && has_enough_input(tty, size)) {
            got = take_input(tty, buf, size);
            break;
        }

        // Wait for more
        long end = wait_for_input(tty, nonblock,
                                  is_canonical ? 0 : get_read_deadline(tty));
        if (end == 0) {
            continue;
        }

        // No more to come: what there is, or the error
        bool has_some = !is_canonical && tty->input_len;
        if (has_some && (end > 0 || end == -EAGAIN)) {
            got = take_input(tty, buf, size);
        } else if (end < 0) {
            err = end;
        }
        break;
    }

    // Copy it out, with the lock free
    if (!err) {
        wake(&tty->writers); // room for a pty master's writes
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    if (err) {
        return err;
    }
    return copy_to_user(user_buf, buf, got) ? -EFAULT : (long)got;
}

// One byte after output processing, waiting for room; 0 or an error.
static long put_char(struct tty *tty, char c, bool nonblock) {
    char processed[2];
    size_t len = process_output(tty, c, processed), done = 0;
    while (done < len) {
        if (tty->hung_up) {
            return -EIO;
        }
        size_t accepted = tty->output_stopped
                              ? 0
                              : tty->output(tty, processed + done, len - done);
        done += accepted;
        if (accepted) {
            continue;
        }
        if (nonblock) {
            return -EAGAIN;
        }
        if (waitq_sleep_intr(&tty->writers) != 0) {
            return -ERESTARTSYS;
        }
    }
    return 0;
}

static long write_chunk(struct tty *tty, const char *text, size_t len,
                        bool nonblock) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    size_t done = 0;
    long err = 0;
    if (tty->hung_up) {
        err = -EIO;
    } else if (tty->termios.c_lflag & TOSTOP) {
        err = check_background(tty, SIGTTOU);
    }
    while (!err && done < len) {
        err = put_char(tty, text[done], nonblock);
        done += !err;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return done ? (long)done : err;
}

// A chunk at a time into the kernel, as the user's buffer is not touched
// under sched_lock.
long tty_write(struct tty *tty, const void *user_buf, size_t size,
               bool nonblock) {
    char chunk[256];
    size_t done = 0;
    long err = 0;
    while (done < size) {
        size_t chunk_len =
            size - done < sizeof(chunk) ? size - done : sizeof(chunk);
        if (copy_from_user(chunk, (const char *)user_buf + done, chunk_len) !=
            0) {
            err = -EFAULT;
            break;
        }
        long written = write_chunk(tty, chunk, chunk_len, nonblock);
        if (written < 0) {
            err = written;
            break;
        }
        done += written;
        if ((size_t)written < chunk_len) {
            break;
        }
    }
    return done ? (long)done : err;
}

// --- ioctl -------------------------------------------------------------------

static bool is_group_in_session(struct tty *tty, pid_t pgid) {
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->pgid == pgid && proc->sid == tty->session &&
            proc->state == PROC_ALIVE) {
            return true;
        }
    }
    return false;
}

static void set_termios(struct tty *tty, const struct termios *termios,
                        bool flush) {
    bool was_canonical = tty->termios.c_lflag & ICANON;
    bool is_canonical = termios->c_lflag & ICANON;
    tty->termios = *termios;
    if (flush) {
        flush_input(tty);
    }
    if (was_canonical && !is_canonical) { // the half line becomes input
        for (size_t i = 0; i < tty->line_len; i++) {
            add_input(tty, tty->line[i]);
        }
        tty->line_len = tty->ready_count = 0;
    } else if (!was_canonical && is_canonical && tty->input_len) {
        tty->ready_lens[0] = tty->input_len; // what is there reads as one line
        tty->ready_head = 0;
        tty->ready_count = 1;
    }
    wake(&tty->readers);
}

// tcflow: hold the output or let it go on, or tell the other end to.
static long control_flow(struct tty *tty, long action) {
    if (action == TCOOFF || action == TCOON) {
        tty->output_stopped = action == TCOOFF;
        wake(&tty->writers);
    } else if (action == TCIOFF || action == TCION) {
        char c = tty->termios.c_cc[action == TCIOFF ? VSTOP : VSTART];
        tty->output(tty, &c, 1);
    } else {
        return -EINVAL;
    }
    return 0;
}

// tcflush; output is never held back here, so there is only input to throw
// away.
static long flush(struct tty *tty, long queue) {
    if (queue < TCIFLUSH || queue > TCIOFLUSH) {
        return -EINVAL;
    }
    if (queue != TCOFLUSH) {
        flush_input(tty);
    }
    return 0;
}

static long set_foreground(struct tty *tty, int pgid) {
    if (curproc()->ctty != tty || !tty->session) {
        return -ENOTTY;
    }
    long err = check_background(tty, SIGTTOU);
    if (err) {
        return err;
    }
    if (pgid <= 0) {
        return -EINVAL;
    }
    if (!is_group_in_session(tty, pgid)) {
        return -EPERM;
    }
    tty->foreground_pgid = pgid;
    return 0;
}

// The terminal for the caller's session, which it must lead and which must have
// none yet.
static long take_as_controlling(struct tty *tty, bool steal) {
    struct proc *proc = curproc();
    if (proc->ctty == tty) {
        return 0;
    }
    if (proc->sid != proc->pid || proc->ctty) {
        return -EPERM;
    }
    if (tty->session && tty->session != proc->sid) {
        if (!steal || proc->cred.euid != 0) {
            return -EPERM;
        }
        release_terminal(tty); // stolen, as root may
    }
    acquire_terminal(tty, proc);
    return 0;
}

static long give_up_terminal(struct tty *tty) {
    struct proc *proc = curproc();
    if (proc->ctty != tty) {
        return -ENOTTY;
    }
    if (proc->sid == proc->pid) {
        release_terminal(tty); // the leader's: the whole session loses it
    } else {
        proc->ctty = nullptr;
    }
    return 0;
}

long tty_ioctl(struct tty *tty, struct file *file, unsigned long request,
               void *arg) {
    (void)file;
    struct termios termios;
    struct winsize window_size;
    int value = 0;
    long err = 0;

    // Copy the argument in, with the lock free
    switch (request) {
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
        err = copy_from_user(&termios, arg, sizeof(termios));
        break;
    case TIOCSWINSZ:
        err = copy_from_user(&window_size, arg, sizeof(window_size));
        break;
    case TIOCSPGRP:
        err = copy_from_user(&value, arg, sizeof(value));
        break;
    }
    if (err) {
        return -EFAULT;
    }

    // Do it, under the lock
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    switch (request) {
    case TCGETS:
        termios = tty->termios;
        break;
    case TCSETS:
    case TCSETSW:
    case TCSETSF:
        if ((err = check_background(tty, SIGTTOU)) == 0) {
            set_termios(tty, &termios, request == TCSETSF);
        }
        break;
    case TCSBRK:
        err = check_background(tty, SIGTTOU);
        break;
    case TCXONC:
        if ((err = check_background(tty, SIGTTOU)) == 0) {
            err = control_flow(tty, (long)arg);
        }
        break;
    case TCFLSH:
        if ((err = check_background(tty, SIGTTOU)) == 0) {
            err = flush(tty, (long)arg);
        }
        break;
    case TIOCGPGRP:
        value = tty->foreground_pgid;
        err = curproc()->ctty == tty ? 0 : -ENOTTY;
        break;
    case TIOCGSID:
        value = tty->session;
        err = curproc()->ctty == tty && tty->session ? 0 : -ENOTTY;
        break;
    case TIOCSPGRP:
        err = set_foreground(tty, value);
        break;
    case TIOCGWINSZ:
        window_size = tty->window_size;
        break;
    case TIOCSWINSZ:
        if (window_size.ws_row != tty->window_size.ws_row ||
            window_size.ws_col != tty->window_size.ws_col) {
            signal_foreground(tty, SIGWINCH);
        }
        tty->window_size = window_size;
        break;
    case FIONREAD:
        value = tty->input_len;
        break;
    case TIOCSCTTY:
        err = take_as_controlling(tty, (long)arg == 1);
        break;
    case TIOCNOTTY:
        err = give_up_terminal(tty);
        break;
    default:
        err = -ENOTTY;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    if (err) {
        return err;
    }

    // Copy the result out, with the lock free again
    switch (request) {
    case TCGETS:
        return copy_to_user(arg, &termios, sizeof(termios));
    case TIOCGWINSZ:
        return copy_to_user(arg, &window_size, sizeof(window_size));
    case TIOCGPGRP:
    case TIOCGSID:
    case FIONREAD:
        return copy_to_user(arg, &value, sizeof(value));
    }
    return 0;
}

// The input side, with sched_lock held; output room is the device's to say.
int tty_poll_locked(struct tty *tty) {
    if (tty->hung_up) {
        return POLLIN | POLLHUP;
    }
    size_t needed = 1;
    if (!tty->termios.c_cc[VTIME] && tty->termios.c_cc[VMIN]) {
        needed = tty->termios.c_cc[VMIN];
    }
    bool is_canonical = tty->termios.c_lflag & ICANON;
    bool is_ready =
        is_canonical ? tty->ready_count > 0 : tty->input_len >= needed;
    return is_ready ? POLLIN : 0;
}
