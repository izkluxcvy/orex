#include <errno.h>
#include <limits.h>
#include <sched.h>
#include <signal.h>
#include <sys/resource.h>
#include <unistd.h>

#define KERNEL_ARG_MAX 32768

static long limit(int resource) {
    struct rlimit rl;
    if (getrlimit(resource, &rl) != 0 || rl.rlim_cur == RLIM_INFINITY) {
        return -1;
    }
    return (long)rl.rlim_cur;
}

long sysconf(int name) {
    switch (name) {
    case _SC_ARG_MAX:
        return KERNEL_ARG_MAX;
    case _SC_CLK_TCK:
        return 100;
    case _SC_NGROUPS_MAX:
        return NGROUPS_MAX;
    case _SC_OPEN_MAX:
    case _SC_STREAM_MAX:
        return limit(RLIMIT_NOFILE);
    case _SC_CHILD_MAX:
        return limit(RLIMIT_NPROC);
    case _SC_SYMLOOP_MAX:
        return SYMLOOP_MAX;
    case _SC_JOB_CONTROL:
        return _POSIX_JOB_CONTROL;
    case _SC_SAVED_IDS:
        return _POSIX_SAVED_IDS;
    case _SC_VERSION:
        return _POSIX_VERSION;
    case _SC_PAGESIZE:
        return PAGESIZE;
    case _SC_LINE_MAX:
        return LINE_MAX;
    case _SC_IOV_MAX:
        return IOV_MAX;
    case _SC_HOST_NAME_MAX:
        return _POSIX_HOST_NAME_MAX;
    case _SC_LOGIN_NAME_MAX:
        return 256;
    case _SC_TTY_NAME_MAX:
        return 32;
    case _SC_RE_DUP_MAX:
        return RE_DUP_MAX;
    case _SC_BC_BASE_MAX:
        return BC_BASE_MAX;
    case _SC_BC_DIM_MAX:
        return BC_DIM_MAX;
    case _SC_BC_SCALE_MAX:
        return BC_SCALE_MAX;
    case _SC_BC_STRING_MAX:
        return BC_STRING_MAX;
    case _SC_COLL_WEIGHTS_MAX:
        return COLL_WEIGHTS_MAX;
    case _SC_EXPR_NEST_MAX:
        return EXPR_NEST_MAX;
    case _SC_THREADS:
    case _SC_THREAD_SAFE_FUNCTIONS:
        return _POSIX_THREADS;
    case _SC_THREAD_KEYS_MAX:
        return PTHREAD_KEYS_MAX;
    case _SC_THREAD_STACK_MIN:
        return PTHREAD_STACK_MIN;
    case _SC_THREAD_DESTRUCTOR_ITERATIONS:
        return PTHREAD_DESTRUCTOR_ITERATIONS;
    case _SC_SEM_VALUE_MAX:
        return SEM_VALUE_MAX;
    case _SC_ASYNCHRONOUS_IO:
    case _SC_MESSAGE_PASSING:
        return 200809L;
    case _SC_AIO_LISTIO_MAX:
        return 64;
    case _SC_AIO_MAX:
    case _SC_MQ_OPEN_MAX:
    case _SC_SEM_NSEMS_MAX:
        return -1;
    case _SC_AIO_PRIO_DELTA_MAX:
        return 0;
    case _SC_XOPEN_CRYPT:
        return _XOPEN_CRYPT;
    case _SC_BARRIERS:
    case _SC_CLOCK_SELECTION:
    case _SC_CPUTIME:
    case _SC_FSYNC:
    case _SC_IPV6:
    case _SC_MAPPED_FILES:
    case _SC_MEMLOCK:
    case _SC_MEMLOCK_RANGE:
    case _SC_MEMORY_PROTECTION:
    case _SC_MONOTONIC_CLOCK:
    case _SC_PRIORITY_SCHEDULING:
    case _SC_READER_WRITER_LOCKS:
    case _SC_REALTIME_SIGNALS:
    case _SC_SEMAPHORES:
    case _SC_SHARED_MEMORY_OBJECTS:
    case _SC_SPAWN:
    case _SC_SPIN_LOCKS:
    case _SC_THREAD_ATTR_STACKADDR:
    case _SC_THREAD_ATTR_STACKSIZE:
    case _SC_THREAD_CPUTIME:
    case _SC_THREAD_PRIORITY_SCHEDULING:
    case _SC_THREAD_PROCESS_SHARED:
    case _SC_TIMEOUTS:
    case _SC_TIMERS:
    case _SC_ADVISORY_INFO:
    case _SC_2_C_BIND:
        return 200809L;
    case _SC_REGEXP:
    case _SC_SHELL:
    case _SC_XOPEN_ENH_I18N:
    case _SC_XOPEN_SHM:
    case _SC_V8_LP64_OFF64:
    case _SC_V7_LP64_OFF64:
        return 1;
    case _SC_XOPEN_VERSION:
        return _XOPEN_VERSION;
    case _SC_RTSIG_MAX:
        return SIGRTMAX - SIGRTMIN + 1;
    case _SC_SIGQUEUE_MAX:
        return 256;
    case _SC_TIMER_MAX:
        return 32;
    case _SC_DELAYTIMER_MAX:
        return INT_MAX;
    case _SC_NSIG:
        return SIGRTMAX + 1;
    case _SC_ATEXIT_MAX:
    case _SC_SS_REPL_MAX:
        return -1;
    case _SC_TYPED_MEMORY_OBJECTS:
    case _SC_2_C_DEV:
    case _SC_2_CHAR_TERM:
    case _SC_2_FORT_RUN:
    case _SC_2_LOCALEDEF:
    case _SC_2_SW_DEV:
    case _SC_2_UPE:
    case _SC_PRIORITIZED_IO:
    case _SC_RAW_SOCKETS:
    case _SC_SPORADIC_SERVER:
    case _SC_SYNCHRONIZED_IO:
    case _SC_THREAD_PRIO_INHERIT:
    case _SC_THREAD_PRIO_PROTECT:
    case _SC_THREAD_ROBUST_PRIO_INHERIT:
    case _SC_THREAD_ROBUST_PRIO_PROTECT:
    case _SC_THREAD_SPORADIC_SERVER:
    case _SC_V8_ILP32_OFF32:
    case _SC_V8_ILP32_OFFBIG:
    case _SC_V8_LPBIG_OFFBIG:
    case _SC_V7_ILP32_OFF32:
    case _SC_V7_ILP32_OFFBIG:
    case _SC_V7_LPBIG_OFFBIG:
    case _SC_XOPEN_REALTIME:
    case _SC_XOPEN_REALTIME_THREADS:
    case _SC_XOPEN_UNIX:
    case _SC_XOPEN_UUCP:
        return -1;
    case _SC_MQ_PRIO_MAX:
        return 32768;
    case _SC_NPROCESSORS_CONF:
    case _SC_NPROCESSORS_ONLN: {
        cpu_set_t set;
        return sched_getaffinity(0, sizeof set, &set) == 0 ? CPU_COUNT(&set)
                                                           : 1;
    }
    case _SC_TZNAME_MAX:
    case _SC_GETGR_R_SIZE_MAX:
    case _SC_GETPW_R_SIZE_MAX:
    case _SC_THREAD_THREADS_MAX:
    case _SC_2_VERSION:
        return -1;
    default:
        errno = EINVAL;
        return -1;
    }
}
