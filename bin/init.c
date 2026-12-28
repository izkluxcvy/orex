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

static volatile sig_atomic_t going;
static volatile sig_atomic_t reread;

static void on_signal(int sig) {
    if (sig == SIGHUP) {
        reread = 1;
    } else if (sig != SIGCHLD) {
        going = sig == SIGUSR1 ? 1 : sig == SIGUSR2 ? 2 : 3;
    }
}

static sigset_t orig;

static pid_t fork_child() {
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction dfl = {.sa_handler = SIG_DFL};
        sigaction(SIGTERM, &dfl, nullptr);
        sigaction(SIGUSR1, &dfl, nullptr);
        sigaction(SIGUSR2, &dfl, nullptr);
        sigaction(SIGCHLD, &dfl, nullptr);
        sigaction(SIGHUP, &dfl, nullptr);
        sigprocmask(SIG_SETMASK, &orig, nullptr);
    }
    return pid;
}

static void run_script(const char *path) {
    if (access(path, R_OK) != 0) {
        return;
    }
    pid_t pid = fork_child();
    if (pid == 0) {
        execl("/bin/sh", "sh", path, (char *)nullptr);
        _exit(127);
    }
    int st;
    while (pid > 0 && waitpid(pid, &st, 0) < 0 && errno == EINTR) {
    }
}

static int reap_all(int ms) {
    for (int t = 0; t <= ms; t += 50) {
        while (waitpid(-1, nullptr, WNOHANG) > 0) {
        }
        if (waitpid(-1, nullptr, WNOHANG) < 0 && errno == ECHILD) {
            return 0;
        }
        nanosleep(&(struct timespec){0, 50 * 1000000L}, nullptr);
    }
    return -1;
}

[[noreturn]] static void go_down(int how) {
    printf("\ninit: system is going down for %s\n", how == 1   ? "halt"
                                                    : how == 2 ? "poweroff"
                                                               : "reboot");
    fflush(stdout);

    // rc.shutdown
    run_script("/etc/rc.shutdown");

    // TERM to all, then kill to those left
    kill(-1, SIGTERM);
    kill(-1, SIGCONT);
    if (reap_all(5000) != 0) {
        puts("init: some did not end; killing them");
        kill(-1, SIGKILL);
        reap_all(2000);
    }

    // Sync and reboot
    sync();
    reboot(how == 1 ? RB_HALT_SYSTEM : how == 2 ? RB_POWER_OFF : RB_AUTOBOOT);
    perror("init: reboot");
    for (;;) {
        pause();
    }
}

#define TTYS_MAX 8

static struct {
    char *argv[8];
    pid_t pid;
    time_t started;
    bool gone;
} ttys[TTYS_MAX];
static int nttys;

static bool same(char **a, char **b) {
    for (; *a && *b; a++, b++) {
        if (strcmp(*a, *b)) {
            return false;
        }
    }
    return !*a && !*b;
}

static void read_ttys() {
    // Open /etc/ttys
    FILE *f = fopen("/etc/ttys", "r");
    if (!f) {
        return;
    }

    // Make all gone
    for (int i = 0; i < nttys; i++) {
        ttys[i].gone = true;
    }

    // Read lines
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *p = line + strspn(line, " \t");
        if (*p == '#' || *p == '\n' || !*p) {
            continue;
        }
        strtok(p, " \t\n");
        char *argv[8] = {0};
        int n = 0;
        for (char *w; n < 7 && (w = strtok(nullptr, " \t\n"));) {
            argv[n++] = w;
        }

        // Keep known ttys
        int known = -1;
        for (int i = 0; i < nttys; i++) {
            known = same(ttys[i].argv, argv) ? i : known;
        }
        if (known >= 0) {
            ttys[known].gone = false;
            if (!ttys[known].pid) {
                ttys[known].pid = -1;
            }
            continue;
        }

        // Add new tty
        if (!n || nttys == TTYS_MAX) {
            continue;
        }
        for (int i = 0; i < n; i++) {
            ttys[nttys].argv[i] = strdup(argv[i]);
        }
        ttys[nttys].pid = -1;
        nttys++;
    }
    fclose(f);
}

static void spawn_tty(int i) {
    time_t now = time(nullptr);
    bool slow = ttys[i].started && now - ttys[i].started < 2;
    ttys[i].started = now;
    ttys[i].pid = fork_child();
    if (ttys[i].pid == 0) {
        if (slow) {
            sleep(5);
        }
        execv(ttys[i].argv[0], ttys[i].argv);
        perror("ttys[i].argv[0]");
        _exit(127);
    }
}

static void logged_out(pid_t pid) {
    setutxent();
    for (struct utmpx *u; (u = getutxent());) {
        if (u->ut_type == USER_PROCESS && u->ut_pid == pid) {
            struct utmpx dead = *u;
            dead.ut_type = DEAD_PROCESS;
            memset(dead.ut_user, 0, sizeof(dead.ut_user));
            pututxline(&dead);
            break;
        }
    }
    endutxent();
}

static pid_t spawn_shell() {
    pid_t pid = fork_child();
    if (pid == 0) {
        // Start session
        setsid();
        int fd = open("/dev/console", O_RDWR);
        if (fd >= 0) {
            dup2(fd, STDIN_FILENO);
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            if (fd > STDERR_FILENO) {
                close(fd);
            }
        }

        // Set environment
        char *argv[] = {"sh", nullptr};
        setenv("TERM", "orex", 0);
        struct passwd *pw = getpwuid(getuid());
        if (pw) {
            setenv("HOME", pw->pw_dir, 0);
            setenv("USER", pw->pw_name, 0);
            setenv("LOGNAME", pw->pw_name, 0);
            setenv("SHELL", pw->pw_shell, 0);
        }

        // Run sh
        execve("/bin/sh", argv, environ);
        perror("init: /bin/sh");
        _exit(127);
    }
    return pid;
}

int main(int argc, char *argv[]) {
    (void)argc, (void)argv;
    printf("init: pid %d\n", getpid());
    struct sigaction sa = {.sa_handler = on_signal};
    sigset_t held;
    sigemptyset(&held);
    int sigs[] = {SIGTERM, SIGUSR1, SIGUSR2, SIGCHLD, SIGHUP};
    for (int i = 0; i < 5; i++) {
        sigaction(sigs[i], &sa, nullptr);
        sigaddset(&held, sigs[i]);
    }
    sigprocmask(SIG_BLOCK, &held, &orig);
    mkdir("/tmp/vi.recover", 01777);
    chmod("/tmp/vi.recover", 01777);
    fflush(stdout);

    // Clear utmpx
    close(
        open("/var/run/utmpx", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));

    run_script("/etc/rc");

    read_ttys();
    pid_t shell = nttys ? 0 : spawn_shell();
    for (int i = 0; i < nttys; i++) {
        spawn_tty(i);
    }
    sigset_t waiting = orig;
    for (int i = 0; i < 5; i++) {
        sigdelset(&waiting, sigs[i]);
    }
    for (;;) {
        if (going) {
            go_down(going);
        }
        if (reread) {
            reread = 0;
            read_ttys();
            for (int i = 0; i < nttys; i++) {
                if (ttys[i].pid == -1) {
                    spawn_tty(i);
                }
            }
        }
        int status;
        pid_t pid = waitpid(-1, &status, WNOHANG);
        if (pid <= 0) {
            sigsuspend(&waiting);
            continue;
        }
        int tty = -1;
        for (int i = 0; i < nttys; i++) {
            if (ttys[i].pid == pid) {
                tty = i;
            }
        }
        if (tty >= 0) {
            logged_out(pid);
            if (ttys[tty].gone) {
                ttys[tty].pid = 0;
            } else {
                spawn_tty(tty);
            }
        } else if (shell && pid == shell) {
            puts("init: shell exited, restarting");
            shell = spawn_shell();
        } else {
            printf("init: reaped orphan pid %d\n", pid);
        }
        fflush(stdout);
    }
}
