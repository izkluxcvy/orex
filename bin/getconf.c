#include <err.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct var {
    const char *name;
    char kind; // s: sysconf, c: confstr, p: pathconf, k: a constant
    long v;
};

#define S(n) {#n, 's', _SC_##n}
#define P(n) {#n, 'p', _PC_##n}
#define K(n) {#n, 'k', n}

static const struct var vars[] = {
    S(ARG_MAX),
    S(CHILD_MAX),
    S(CLK_TCK),
    S(NGROUPS_MAX),
    S(OPEN_MAX),
    S(STREAM_MAX),
    S(TZNAME_MAX),
    S(PAGESIZE),
    {"PAGE_SIZE", 's', _SC_PAGE_SIZE},
    S(LINE_MAX),
    S(IOV_MAX),
    S(HOST_NAME_MAX),
    S(LOGIN_NAME_MAX),
    S(TTY_NAME_MAX),
    S(SYMLOOP_MAX),
    S(RE_DUP_MAX),
    S(BC_BASE_MAX),
    S(BC_DIM_MAX),
    S(BC_SCALE_MAX),
    S(BC_STRING_MAX),
    S(COLL_WEIGHTS_MAX),
    S(EXPR_NEST_MAX),
    S(GETGR_R_SIZE_MAX),
    S(GETPW_R_SIZE_MAX),
    S(NPROCESSORS_CONF),
    S(NPROCESSORS_ONLN),
    S(THREAD_KEYS_MAX),
    S(THREAD_STACK_MIN),
    S(THREAD_THREADS_MAX),
    S(THREAD_DESTRUCTOR_ITERATIONS),
    S(SEM_VALUE_MAX),
    S(AIO_LISTIO_MAX),
    S(AIO_MAX),
    S(AIO_PRIO_DELTA_MAX),
    S(MQ_OPEN_MAX),
    S(MQ_PRIO_MAX),
    S(SEM_NSEMS_MAX),
    S(ATEXIT_MAX),
    S(DELAYTIMER_MAX),
    S(RTSIG_MAX),
    S(SIGQUEUE_MAX),
    S(TIMER_MAX),
    S(SS_REPL_MAX),
    S(NSIG),
    {"_POSIX_VERSION", 's', _SC_VERSION},
    {"POSIX2_VERSION", 's', _SC_2_VERSION},
    {"_XOPEN_VERSION", 's', _SC_XOPEN_VERSION},
    {"POSIX2_C_BIND", 's', _SC_2_C_BIND},
    {"POSIX2_C_DEV", 's', _SC_2_C_DEV},
    {"POSIX2_CHAR_TERM", 's', _SC_2_CHAR_TERM},
    {"POSIX2_FORT_RUN", 's', _SC_2_FORT_RUN},
    {"POSIX2_LOCALEDEF", 's', _SC_2_LOCALEDEF},
    {"POSIX2_SW_DEV", 's', _SC_2_SW_DEV},
    {"POSIX2_UPE", 's', _SC_2_UPE},
    {"_POSIX_ADVISORY_INFO", 's', _SC_ADVISORY_INFO},
    {"_POSIX_ASYNCHRONOUS_IO", 's', _SC_ASYNCHRONOUS_IO},
    {"_POSIX_BARRIERS", 's', _SC_BARRIERS},
    {"_POSIX_CLOCK_SELECTION", 's', _SC_CLOCK_SELECTION},
    {"_POSIX_CPUTIME", 's', _SC_CPUTIME},
    {"_POSIX_FSYNC", 's', _SC_FSYNC},
    {"_POSIX_IPV6", 's', _SC_IPV6},
    {"_POSIX_JOB_CONTROL", 's', _SC_JOB_CONTROL},
    {"_POSIX_MAPPED_FILES", 's', _SC_MAPPED_FILES},
    {"_POSIX_MEMLOCK", 's', _SC_MEMLOCK},
    {"_POSIX_MEMLOCK_RANGE", 's', _SC_MEMLOCK_RANGE},
    {"_POSIX_MEMORY_PROTECTION", 's', _SC_MEMORY_PROTECTION},
    {"_POSIX_MESSAGE_PASSING", 's', _SC_MESSAGE_PASSING},
    {"_POSIX_MONOTONIC_CLOCK", 's', _SC_MONOTONIC_CLOCK},
    {"_POSIX_PRIORITIZED_IO", 's', _SC_PRIORITIZED_IO},
    {"_POSIX_PRIORITY_SCHEDULING", 's', _SC_PRIORITY_SCHEDULING},
    {"_POSIX_RAW_SOCKETS", 's', _SC_RAW_SOCKETS},
    {"_POSIX_READER_WRITER_LOCKS", 's', _SC_READER_WRITER_LOCKS},
    {"_POSIX_REALTIME_SIGNALS", 's', _SC_REALTIME_SIGNALS},
    {"_POSIX_REGEXP", 's', _SC_REGEXP},
    {"_POSIX_SAVED_IDS", 's', _SC_SAVED_IDS},
    {"_POSIX_SEMAPHORES", 's', _SC_SEMAPHORES},
    {"_POSIX_SHARED_MEMORY_OBJECTS", 's', _SC_SHARED_MEMORY_OBJECTS},
    {"_POSIX_SHELL", 's', _SC_SHELL},
    {"_POSIX_SPAWN", 's', _SC_SPAWN},
    {"_POSIX_SPIN_LOCKS", 's', _SC_SPIN_LOCKS},
    {"_POSIX_SPORADIC_SERVER", 's', _SC_SPORADIC_SERVER},
    {"_POSIX_SYNCHRONIZED_IO", 's', _SC_SYNCHRONIZED_IO},
    {"_POSIX_THREAD_ATTR_STACKADDR", 's', _SC_THREAD_ATTR_STACKADDR},
    {"_POSIX_THREAD_ATTR_STACKSIZE", 's', _SC_THREAD_ATTR_STACKSIZE},
    {"_POSIX_THREAD_CPUTIME", 's', _SC_THREAD_CPUTIME},
    {"_POSIX_THREAD_PRIO_INHERIT", 's', _SC_THREAD_PRIO_INHERIT},
    {"_POSIX_THREAD_PRIO_PROTECT", 's', _SC_THREAD_PRIO_PROTECT},
    {"_POSIX_THREAD_PRIORITY_SCHEDULING", 's', _SC_THREAD_PRIORITY_SCHEDULING},
    {"_POSIX_THREAD_PROCESS_SHARED", 's', _SC_THREAD_PROCESS_SHARED},
    {"_POSIX_THREAD_ROBUST_PRIO_INHERIT", 's', _SC_THREAD_ROBUST_PRIO_INHERIT},
    {"_POSIX_THREAD_ROBUST_PRIO_PROTECT", 's', _SC_THREAD_ROBUST_PRIO_PROTECT},
    {"_POSIX_THREAD_SAFE_FUNCTIONS", 's', _SC_THREAD_SAFE_FUNCTIONS},
    {"_POSIX_THREAD_SPORADIC_SERVER", 's', _SC_THREAD_SPORADIC_SERVER},
    {"_POSIX_THREADS", 's', _SC_THREADS},
    {"_POSIX_TIMEOUTS", 's', _SC_TIMEOUTS},
    {"_POSIX_TIMERS", 's', _SC_TIMERS},
    {"_POSIX_TYPED_MEMORY_OBJECTS", 's', _SC_TYPED_MEMORY_OBJECTS},
    {"_POSIX_V8_ILP32_OFF32", 's', _SC_V8_ILP32_OFF32},
    {"_POSIX_V8_ILP32_OFFBIG", 's', _SC_V8_ILP32_OFFBIG},
    {"_POSIX_V8_LP64_OFF64", 's', _SC_V8_LP64_OFF64},
    {"_POSIX_V8_LPBIG_OFFBIG", 's', _SC_V8_LPBIG_OFFBIG},
    {"_POSIX_V7_ILP32_OFF32", 's', _SC_V7_ILP32_OFF32},
    {"_POSIX_V7_ILP32_OFFBIG", 's', _SC_V7_ILP32_OFFBIG},
    {"_POSIX_V7_LP64_OFF64", 's', _SC_V7_LP64_OFF64},
    {"_POSIX_V7_LPBIG_OFFBIG", 's', _SC_V7_LPBIG_OFFBIG},
    {"_XOPEN_CRYPT", 's', _SC_XOPEN_CRYPT},
    {"_XOPEN_ENH_I18N", 's', _SC_XOPEN_ENH_I18N},
    {"_XOPEN_REALTIME", 's', _SC_XOPEN_REALTIME},
    {"_XOPEN_REALTIME_THREADS", 's', _SC_XOPEN_REALTIME_THREADS},
    {"_XOPEN_SHM", 's', _SC_XOPEN_SHM},
    {"_XOPEN_UNIX", 's', _SC_XOPEN_UNIX},
    {"_XOPEN_UUCP", 's', _SC_XOPEN_UUCP},
    {"PATH", 'c', _CS_PATH},
    {"V8_ENV", 'c', _CS_V8_ENV},
    {"V7_ENV", 'c', _CS_V7_ENV},
    {"POSIX_V8_LP64_OFF64_CFLAGS", 'c', _CS_POSIX_V8_LP64_OFF64_CFLAGS},
    {"POSIX_V8_LP64_OFF64_LDFLAGS", 'c', _CS_POSIX_V8_LP64_OFF64_LDFLAGS},
    {"POSIX_V8_LP64_OFF64_LIBS", 'c', _CS_POSIX_V8_LP64_OFF64_LIBS},
    {"POSIX_V8_WIDTH_RESTRICTED_ENVS", 'c', _CS_POSIX_V8_WIDTH_RESTRICTED_ENVS},
    {"POSIX_V7_LP64_OFF64_CFLAGS", 'c', _CS_POSIX_V7_LP64_OFF64_CFLAGS},
    {"POSIX_V7_LP64_OFF64_LDFLAGS", 'c', _CS_POSIX_V7_LP64_OFF64_LDFLAGS},
    {"POSIX_V7_LP64_OFF64_LIBS", 'c', _CS_POSIX_V7_LP64_OFF64_LIBS},
    {"POSIX_V7_WIDTH_RESTRICTED_ENVS", 'c', _CS_POSIX_V7_WIDTH_RESTRICTED_ENVS},
    P(LINK_MAX),
    P(MAX_CANON),
    P(MAX_INPUT),
    P(NAME_MAX),
    P(PATH_MAX),
    P(PIPE_BUF),
    P(FILESIZEBITS),
    P(SYMLINK_MAX),
    P(TEXTDOMAIN_MAX),
    P(ALLOC_SIZE_MIN),
    P(REC_INCR_XFER_SIZE),
    P(REC_MAX_XFER_SIZE),
    P(REC_MIN_XFER_SIZE),
    P(REC_XFER_ALIGN),
    {"POSIX2_SYMLINKS", 'p', _PC_2_SYMLINKS},
    {"_POSIX_CHOWN_RESTRICTED", 'p', _PC_CHOWN_RESTRICTED},
    {"_POSIX_NO_TRUNC", 'p', _PC_NO_TRUNC},
    {"_POSIX_VDISABLE", 'p', _PC_VDISABLE},
    {"_POSIX_ASYNC_IO", 'p', _PC_ASYNC_IO},
    {"_POSIX_PRIO_IO", 'p', _PC_PRIO_IO},
    {"_POSIX_SYNC_IO", 'p', _PC_SYNC_IO},
    {"_POSIX_TIMESTAMP_RESOLUTION", 'p', _PC_TIMESTAMP_RESOLUTION},
    K(CHAR_BIT),
    K(CHAR_MAX),
    K(CHAR_MIN),
    K(INT_MAX),
    K(INT_MIN),
    K(LONG_BIT),
    K(LONG_MAX),
    K(LONG_MIN),
    K(MB_LEN_MAX),
    K(SCHAR_MAX),
    K(SCHAR_MIN),
    K(SHRT_MAX),
    K(SHRT_MIN),
    K(SSIZE_MAX),
    K(UCHAR_MAX),
    K(UINT_MAX),
    K(USHRT_MAX),
    K(WORD_BIT),
    K(NL_ARGMAX),
    K(NL_LANGMAX),
    K(NL_MSGMAX),
    K(NL_SETMAX),
    K(NL_TEXTMAX),
    K(NZERO),
    K(GETENTROPY_MAX),
    K(_POSIX_ARG_MAX),
    K(_POSIX_CHILD_MAX),
    K(_POSIX_LINK_MAX),
    K(_POSIX_MAX_CANON),
    K(_POSIX_MAX_INPUT),
    K(_POSIX_NAME_MAX),
    K(_POSIX_NGROUPS_MAX),
    K(_POSIX_OPEN_MAX),
    K(_POSIX_PATH_MAX),
    K(_POSIX_PIPE_BUF),
    K(_POSIX_SSIZE_MAX),
    K(_POSIX_STREAM_MAX),
    K(_POSIX_TZNAME_MAX),
    K(_POSIX2_BC_BASE_MAX),
    K(_POSIX2_BC_DIM_MAX),
    K(_POSIX2_BC_SCALE_MAX),
    K(_POSIX2_BC_STRING_MAX),
    K(_POSIX2_COLL_WEIGHTS_MAX),
    K(_POSIX2_EXPR_NEST_MAX),
    K(_POSIX2_LINE_MAX),
    K(_POSIX2_RE_DUP_MAX),
    K(_XOPEN_IOV_MAX),
    K(_XOPEN_NAME_MAX),
    K(_XOPEN_PATH_MAX),
};

int main(int argc, char **argv) {
    // Parse the options
    int c;
    while ((c = getopt(argc, argv, "v:")) != -1) {
        if (c != 'v') {
            goto usage;
        }
        if (strcmp(optarg, "POSIX_V8_LP64_OFF64") &&
            strcmp(optarg, "POSIX_V7_LP64_OFF64")) {
            errx(1, "%s: not a supported environment", optarg);
        }
    }
    int n = argc - optind;
    if (n < 1 || n > 2) {
    usage:
        fputs("usage: getconf [-v spec] system_var\n       getconf [-v spec] "
              "path_var pathname\n",
              stderr);
        return 1;
    }

    // Find the name
    const char *name = argv[optind];
    if (!strncmp(name, "_SC_", 4) || !strncmp(name, "_PC_", 4) ||
        !strncmp(name, "_CS_", 4)) {
        name += 4; // the symbol's prefix is allowed too
    }
    for (size_t i = 0; i < sizeof vars / sizeof *vars; i++) {
        const struct var *v = &vars[i];
        if (strcmp(v->name, name)) {
            continue;
        }
        if ((v->kind == 'p') != (n == 2)) {
            goto usage;
        }

        // Ask for its value, the way it is kept
        long r;
        errno = 0;
        switch (v->kind) {
        case 'c': {
            size_t len = confstr(v->v, NULL, 0);
            char *buf = malloc(len ? len : 1);
            if (!buf) {
                err(1, NULL);
            }
            confstr(v->v, buf, len);
            puts(buf);
            return 0;
        }
        case 'k':
            printf("%ld\n", v->v);
            return 0;
        case 's':
            r = sysconf(v->v);
            break;
        default:
            r = pathconf(argv[optind + 1], v->v);
        }
        if (r == -1 && errno) {
            err(1, "%s", n == 2 ? argv[optind + 1] : name);
        }
        if (r == -1) {
            puts("undefined");
        } else {
            printf("%ld\n", r);
        }
        return 0;
    }
    errx(1, "%s: no such variable", argv[optind]);
}
