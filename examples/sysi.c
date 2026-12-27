#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <ulimit.h>
#include <unistd.h>

int main(void) {
    struct utsname u;
    uname(&u);
    printf("%s %s %s %s %s\n", u.sysname, u.nodename, u.release, u.version,
           u.machine);
    sethostname("box", 3);
    char name[64];
    gethostname(name, sizeof name);
    printf("hostname now %s\n", name);

    printf("nice %d, after nice(5) %d, back to 0: %s\n",
           getpriority(PRIO_PROCESS, 0), nice(5),
           setpriority(PRIO_PROCESS, 0, 0) ? strerror(errno) : "done (root)");
    struct sched_param sp = {.sched_priority = 10};
    sched_setscheduler(0, SCHED_FIFO, &sp);
    sched_getparam(0, &sp);
    printf("policy %s, priority %d, range %d-%d\n",
           sched_getscheduler(0) == SCHED_FIFO ? "FIFO" : "other",
           sp.sched_priority, sched_get_priority_min(SCHED_FIFO),
           sched_get_priority_max(SCHED_FIFO));
    sp.sched_priority = 0;
    sched_setscheduler(0, SCHED_OTHER, &sp);

    printf("sysconf: %ld CPUs, page %ld, %ld ticks/s, %ld files, ARG_MAX %ld, "
           "POSIX %ld\n",
           sysconf(_SC_NPROCESSORS_ONLN), sysconf(_SC_PAGESIZE),
           sysconf(_SC_CLK_TCK), sysconf(_SC_OPEN_MAX), sysconf(_SC_ARG_MAX),
           sysconf(_SC_VERSION));
    struct statvfs st;
    statvfs("/", &st);
    printf("/: %lu of %lu blocks of %lu bytes free, names up to %lu\n",
           (unsigned long)st.f_bavail, (unsigned long)st.f_blocks, st.f_frsize,
           st.f_namemax);
    printf("ulimit -f: %ld\n", ulimit(UL_GETFSIZE));
    return 0;
}
