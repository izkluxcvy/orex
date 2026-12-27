#include <err.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t fired,
    passed; // the time is up; a signal to pass on
static int foreground;
static pid_t child;

static double duration(const char *s) {
    char *e;
    double d = strtod(s, &e);
    if (e == s || !(d >= 0)) {
        errx(125, "%s: bad duration", s);
    }
    switch (*e) {
    case 0:
    case 's':
        break;
    case 'm':
        d *= 60;
        break;
    case 'h':
        d *= 3600;
        break;
    case 'd':
        d *= 86400;
        break;
    default:
        errx(125, "%s: bad duration", s);
    }
    if (*e && e[1]) {
        errx(125, "%s: bad duration", s);
    }
    return d < 1e15 ? d : 1e15; // what a time_t holds
}

static int signal_of(const char *s) {
    int sig;
    if (!strncmp(s, "SIG", 3)) {
        s += 3;
    }
    if (str2sig(s, &sig)) {
        errx(125, "%s: no such signal", s);
    }
    return sig;
}

static void on_alarm(int sig) {
    (void)sig;
    fired = 1;
}

static void on_signal(int sig, siginfo_t *si, void *context) {
    (void)context;
    if (si->si_pid != getpid()) { // our own, sent to the group, comes here too
        passed = sig;
    }
}

static void on_child(int sig) { (void)sig; } // only to end sigsuspend

static void send(int sig) { kill(foreground ? child : -getpgrp(), sig); }

static void arm(double t) {
    timer_t tm;
    struct sigevent ev = {.sigev_notify = SIGEV_SIGNAL, .sigev_signo = SIGALRM};
    struct itimerspec it = {
        .it_value = {(time_t)t, (long)((t - (double)(time_t)t) * 1e9)}};
    if (t <= 0) {
        return; // no limit
    }
    if (t < 1e-9) {
        it.it_value.tv_nsec = 1; // 0 would disarm it
    }
    if (timer_create(CLOCK_MONOTONIC, &ev, &tm) ||
        timer_settime(tm, 0, &it, NULL)) {
        err(125, "timer");
    }
}

int main(int argc, char **argv) {
    // Parse the options; read the limit
    int preserve = 0, sig = SIGTERM, c;
    double kill_after = 0;
    while ((c = getopt(argc, argv, "fpk:s:")) != -1) {
        switch (c) {
        case 'f':
            foreground = 1;
            break;
        case 'p':
            preserve = 1;
            break;
        case 'k':
            kill_after = duration(optarg);
            break;
        case 's':
            sig = signal_of(optarg);
            break;
        default:
            goto usage;
        }
    }
    if (argc - optind < 2) {
    usage:
        fputs("usage: timeout [-fp] [-k time] [-s signal] duration utility "
              "[argument...]\n",
              stderr);
        return 125;
    }
    double limit = duration(argv[optind]);
    if (!foreground) {
        setpgid(0, 0); // the utility and what it starts, signalled as one
    }

    // Set handlers; hold the signals except while waiting
    // Held but while waiting: none comes between a look at the flags and the
    // sleep.
    sigset_t held, orig;
    sigemptyset(&held);
    struct sigaction sa = {.sa_handler = on_alarm};
    sigaction(SIGALRM, &sa, NULL), sigaddset(&held, SIGALRM);
    sa.sa_handler = on_child;
    sigaction(SIGCHLD, &sa, NULL), sigaddset(&held, SIGCHLD);
    sa.sa_sigaction = on_signal, sa.sa_flags = SA_SIGINFO;
    int passing[] = {SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGUSR1, SIGUSR2};
    for (size_t i = 0; i < sizeof passing / sizeof *passing; i++) {
        sigaction(passing[i], &sa, NULL), sigaddset(&held, passing[i]);
    }
    sigprocmask(SIG_BLOCK, &held, &orig);

    // Run it
    if ((child = fork()) < 0) {
        err(125, "fork");
    }
    if (child ==
        0) { // the defaults first, then what was held comes, to the utility
        signal(SIGALRM, SIG_DFL), signal(SIGCHLD, SIG_DFL);
        for (size_t i = 0; i < sizeof passing / sizeof *passing; i++) {
            signal(passing[i], SIG_DFL);
        }
        sigprocmask(SIG_SETMASK, &orig, NULL);
        execvp(argv[optind + 1], argv + optind + 1);
        int e = errno;
        warn("%s", argv[optind + 1]);
        _exit(e == ENOENT ? 127 : 126);
    }

    // Wait: it ends, or the time does
    arm(limit);
    int timed_out = 0, st;
    for (;;) {
        // Has it ended?
        pid_t r = waitpid(child, &st, WNOHANG);
        if (r == child) {
            break;
        }
        if (r < 0 && errno != EINTR) {
            err(125, "wait");
        }

        // Sleep till a signal comes
        if (!passed && !fired) {
            sigsuspend(&orig);
        }

        // One for us: pass it on
        if (passed) {
            int s = passed;
            passed = 0;
            send(s);
        }

        // The time is up: the signal, or after -k's time too, SIGKILL
        if (fired && !timed_out) {
            timed_out = 1, fired = 0;
            if (!foreground) {
                signal(sig, SIG_IGN); // not at ourselves
            }
            send(sig);
            if (sig != SIGKILL && sig != SIGCONT) {
                send(SIGCONT);
            }
            if (kill_after > 0) {
                arm(kill_after);
            }
        } else if (fired && timed_out) {
            fired = 0;
            send(SIGKILL);
        }
    }

    // End as it did, or with 124
    if (timed_out && !preserve) {
        return 124;
    }
    if (WIFSIGNALED(st)) {
        int s = WTERMSIG(st);
        signal(s, SIG_DFL); // ending the same way, as POSIX asks
        sigset_t set;
        sigemptyset(&set), sigaddset(&set, s);
        sigprocmask(SIG_UNBLOCK, &set, NULL);
        kill(getpid(), s);
        return 128 + s;
    }
    return WEXITSTATUS(st);
}
