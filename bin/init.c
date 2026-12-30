#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utmpx.h>

// --- what is asked of it, by signals -----------------------------------------

// As busybox's init has them: SIGTERM to reboot, SIGUSR1 to halt, SIGUSR2 to
// power off.
struct ending {
    int sig;
    const char *name;
    int reboot_command;
};

#define ENDING_COUNT 3
static const struct ending ENDINGS[ENDING_COUNT] = {
    {SIGTERM, "reboot", RB_AUTOBOOT},
    {SIGUSR1, "halt", RB_HALT_SYSTEM},
    {SIGUSR2, "poweroff", RB_POWER_OFF},
};

// All the signals that it catches. SIGCHLD only wakes it; SIGHUP is to read
// /etc/ttys again.
#define CAUGHT_COUNT 5
static const int CAUGHT_SIGNALS[CAUGHT_COUNT] = {SIGTERM, SIGUSR1, SIGUSR2,
                                                 SIGCHLD, SIGHUP};

static volatile sig_atomic_t ending_signal; // which one came, or 0
static volatile sig_atomic_t must_read_ttys;

// the signal mask it was born with, for its children
static sigset_t first_mask;

static void note_signal(int sig) {
    if (sig == SIGHUP) {
        must_read_ttys = true;
    } else if (sig != SIGCHLD) {
        ending_signal = sig;
    }
}

// Catch them; but hold them until it waits, so that none comes between its look
// and its sleep.
static void catch_signals() {
    struct sigaction action = {.sa_handler = note_signal};
    sigset_t held;
    sigemptyset(&held);
    for (int i = 0; i < CAUGHT_COUNT; i++) {
        sigaction(CAUGHT_SIGNALS[i], &action, nullptr);
        sigaddset(&held, CAUGHT_SIGNALS[i]);
    }
    sigprocmask(SIG_BLOCK, &held, &first_mask);
}

static void sleep_until_signal() {
    sigset_t mask = first_mask;
    for (int i = 0; i < CAUGHT_COUNT; i++) {
        sigdelset(&mask, CAUGHT_SIGNALS[i]);
    }
    sigsuspend(&mask);
}

// --- start programs ----------------------------------------------------------

// fork, the child's signals as init found them.
static pid_t fork_child() {
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction action = {.sa_handler = SIG_DFL};
        for (int i = 0; i < CAUGHT_COUNT; i++) {
            sigaction(CAUGHT_SIGNALS[i], &action, nullptr);
        }
        sigprocmask(SIG_SETMASK, &first_mask, nullptr);
    }
    return pid;
}

// Run a script, if it is there, to its end.
static void run_script(const char *path) {
    if (access(path, R_OK) != 0) {
        return;
    }
    pid_t pid = fork_child();
    if (pid == 0) {
        execl("/bin/sh", "sh", path, (char *)nullptr);
        _exit(127);
    }
    while (pid > 0 && waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
    }
}

// --- the end -----------------------------------------------------------------

#define TERM_WAIT_MS 5000 // how long everyone has to end by themselves
#define KILL_WAIT_MS 2000
#define REAP_STEP_MS 50

// Reap everyone as they end; false if some are still there when the time is up.
static bool reap_everyone(int wait_ms) {
    for (int waited_ms = 0; waited_ms <= wait_ms; waited_ms += REAP_STEP_MS) {
        pid_t pid;
        do {
            pid = waitpid(-1, nullptr, WNOHANG);
        } while (pid > 0);
        if (pid < 0 && errno == ECHILD) {
            return true;
        }
        nanosleep(&(struct timespec){.tv_nsec = REAP_STEP_MS * 1000000L},
                  nullptr);
    }
    return false;
}

[[noreturn]] static void go_down(const struct ending *ending) {
    printf("\ninit: system is going down for %s\n", ending->name);
    fflush(stdout);
    run_script("/etc/rc.shutdown");

    // Send TERM to all, then KILL to those left
    kill(-1, SIGTERM);
    kill(-1, SIGCONT); // the stopped ones too
    if (!reap_everyone(TERM_WAIT_MS)) {
        puts("init: some did not end; killing them");
        kill(-1, SIGKILL);
        reap_everyone(KILL_WAIT_MS);
    }

    // Sync, then reboot
    sync();
    reboot(ending->reboot_command);
    perror("init: reboot");
    for (;;) {
        pause();
    }
}

static void go_down_if_asked() {
    for (int i = 0; i < ENDING_COUNT; i++) {
        if (ENDINGS[i].sig == ending_signal) {
            go_down(&ENDINGS[i]);
        }
    }
}

// --- terminals ---------------------------------------------------------------

// /etc/ttys: a terminal and the command for it on each line, as "console
// /bin/getty console".
#define MAX_TTYS 8
#define MAX_ARGS 7

#define QUICK_DEATH_SECONDS 2 // a getty that ended sooner has something wrong
#define SLOW_START_SECONDS  5

struct tty {
    char *argv[MAX_ARGS + 1];
    pid_t getty_pid; // 0: none is running
    time_t start_time;
    bool is_listed; // the file has its line
};

static struct tty ttys[MAX_TTYS];
static int tty_count;

static bool has_argv(const struct tty *tty, char *const *argv) {
    int i = 0;
    while (tty->argv[i] && argv[i] && strcmp(tty->argv[i], argv[i]) == 0) {
        i++;
    }
    return !tty->argv[i] && !argv[i];
}

static struct tty *find_tty(char *const *argv) {
    for (int i = 0; i < tty_count; i++) {
        if (has_argv(&ttys[i], argv)) {
            return &ttys[i];
        }
    }
    return nullptr;
}

// A place for a new one: that of one that is gone, or the next; null if there
// is none.
static struct tty *find_free_tty() {
    for (int i = 0; i < tty_count; i++) {
        if (!ttys[i].is_listed && !ttys[i].getty_pid) {
            return &ttys[i];
        }
    }
    return tty_count < MAX_TTYS ? &ttys[tty_count++] : nullptr;
}

static void add_tty(char *const *argv) {
    struct tty *tty = find_free_tty();
    if (!tty) {
        return;
    }
    for (int i = 0; i <= MAX_ARGS; i++) {
        free(tty->argv[i]);
        tty->argv[i] = argv[i] ? strdup(argv[i]) : nullptr;
    }
    tty->start_time = 0;
    tty->is_listed = true;
}

// The command on a line, cut into words; false if there is none.
static bool parse_ttys_line(char *line, char *argv[MAX_ARGS + 1]) {
    static const char SPACES[] = " \t\n";

    // for the reader: the command says it again
    char *name = strtok(line, SPACES);
    if (!name || *name == '#') {
        return false;
    }
    int count = 0;
    while (count < MAX_ARGS && (argv[count] = strtok(nullptr, SPACES))) {
        count++;
    }
    argv[count] = nullptr;
    return count > 0;
}

// Read the file. Those whose line is gone keep their getty until it ends, and
// get no other.
static void read_ttys() {
    FILE *file = fopen("/etc/ttys", "r");
    if (!file) {
        return;
    }
    for (int i = 0; i < tty_count; i++) {
        ttys[i].is_listed = false; // until its line is seen
    }

    char line[256];
    while (fgets(line, sizeof line, file)) {
        char *argv[MAX_ARGS + 1] = {};
        if (!parse_ttys_line(line, argv)) {
            continue;
        }
        struct tty *known = find_tty(argv);
        if (known) {
            known->is_listed = true;
        } else {
            add_tty(argv);
        }
    }
    fclose(file);
}

// A getty, again; one that keeps dying at once waits a while first.
static void start_getty(struct tty *tty) {
    time_t now = time(nullptr);
    bool is_quick =
        tty->start_time && now - tty->start_time < QUICK_DEATH_SECONDS;
    tty->start_time = now;
    pid_t pid = fork_child();
    if (pid == 0) {
        if (is_quick) {
            sleep(SLOW_START_SECONDS);
        }
        execv(tty->argv[0], tty->argv);
        perror(tty->argv[0]);
        _exit(127);
    }
    // with no room for a process, try again later
    tty->getty_pid = pid > 0 ? pid : 0;
}

static void start_missing_gettys() {
    for (int i = 0; i < tty_count; i++) {
        if (ttys[i].is_listed && !ttys[i].getty_pid) {
            start_getty(&ttys[i]);
        }
    }
}

// Whoever that terminal had is gone from who's list.
static void record_logout(pid_t pid) {
    setutxent();
    struct utmpx *entry;
    while ((entry = getutxent())) {
        if (entry->ut_type == USER_PROCESS && entry->ut_pid == pid) {
            struct utmpx dead = *entry;
            dead.ut_type = DEAD_PROCESS;
            dead.ut_tv.tv_sec = time(nullptr);
            memset(dead.ut_user, 0, sizeof dead.ut_user);
            pututxline(&dead);
            break;
        }
    }
    endutxent();
}

// Nobody is logged in when it boots; /var/run is /run, new each boot.
static void start_login_records() {
    close(
        open("/var/run/utmpx", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
    struct utmpx boot = {.ut_type = BOOT_TIME, .ut_tv.tv_sec = time(nullptr)};
    pututxline(&boot);
    endutxent();
}

// --- a shell on the console, with no /etc/ttys -------------------------------

// What a getty and login would put into the environment.
static void set_environment() {
    setenv("TERM", "orex", 0);
    struct passwd *user = getpwuid(getuid());
    if (user) {
        setenv("HOME", user->pw_dir, 0);
        setenv("USER", user->pw_name, 0);
        setenv("LOGNAME", user->pw_name, 0);
        setenv("SHELL", user->pw_shell, 0);
    }
}

// As a getty would: a new session, with the console as its terminal.
static pid_t start_console_shell() {
    pid_t pid = fork_child();
    if (pid != 0) {
        return pid;
    }
    setsid();
    int fd = open("/dev/console", O_RDWR); // becomes the controlling one
    if (fd >= 0) {
        dup2(fd, STDIN_FILENO);
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        if (fd > STDERR_FILENO) {
            close(fd);
        }
    }
    set_environment();
    execl("/bin/sh", "sh", (char *)nullptr);
    perror("init: /bin/sh");
    _exit(127);
}

// --- main --------------------------------------------------------------------

static pid_t console_shell_pid; // 0 if there are gettys

// A child ended: whose was it? Start that again.
static void replace_child(pid_t pid) {
    for (int i = 0; i < tty_count; i++) {
        if (ttys[i].getty_pid == pid) {
            record_logout(pid);
            ttys[i].getty_pid = 0;
            start_missing_gettys(); // this one, unless its line was taken away
            return;
        }
    }
    if (pid == console_shell_pid) {
        puts("init: shell exited, restarting");
        console_shell_pid = start_console_shell();
    } else {
        printf("init: reaped orphan pid %d\n", pid);
    }
}

// As a boot script would: where vi keeps what it can recover.
static void make_vi_recovery_dir() {
    mkdir("/tmp/vi.recover", 01777);
    chmod("/tmp/vi.recover", 01777);
}

int main() {
    printf("init: pid %d\n", getpid());
    fflush(stdout);
    catch_signals();
    make_vi_recovery_dir();
    start_login_records();

    // Run the boot's own script, done before anyone logs in
    run_script("/etc/rc");

    // Start the gettys; with no /etc/ttys, a shell on the console
    read_ttys();
    start_missing_gettys();
    if (tty_count == 0) {
        console_shell_pid = start_console_shell();
    }

    // Work until the end
    for (;;) {
        go_down_if_asked();
        if (must_read_ttys) {
            must_read_ttys = false;
            read_ttys();
            start_missing_gettys();
        }
        pid_t pid = waitpid(-1, nullptr, WNOHANG);
        if (pid > 0) {
            replace_child(pid);
            fflush(stdout);
        } else {
            sleep_until_signal();
        }
    }
}
