#include <stddef.h>
#include <stdint.h>

#include <cred.h>
#include <errno.h>
#include <exec.h>
#include <fd.h>
#include <futex.h>
#include <host.h>
#include <ipc.h>
#include <ktime.h>
#include <printf.h>
#include <proc.h>
#include <random.h>
#include <resource.h>
#include <sched.h>
#include <signal.h>
#include <socket.h>
#include <syscall.h>
#include <thread.h>
#include <vfs.h>
#include <vm.h>

#include "user.h"

// Only the numbers: each goes to its sys_ function, in the file that does the
// work.
long syscall_dispatch(long nr, long a0, long a1, long a2, long a3, long a4,
                      long a5) {
    switch (nr) {
    case SYS_mmap:
        return sys_mmap(a0, a1, a2, a3, a4, a5);
    case SYS_mprotect:
        return sys_mprotect(a0, a1, a2);
    case SYS_munmap:
        return sys_munmap(a0, a1);
    case SYS_brk:
        return sys_brk(a0);
    case SYS_read:
        return sys_read(a0, (void *)a1, a2);
    case SYS_write:
        return sys_write(a0, (const void *)a1, a2);
    case SYS_readv:
        return sys_readv(a0, (const void *)a1, a2);
    case SYS_writev:
        return sys_writev(a0, (const void *)a1, a2);
    case SYS_pread64:
        return sys_pread64(a0, (void *)a1, a2, a3);
    case SYS_pwrite64:
        return sys_pwrite64(a0, (const void *)a1, a2, a3);
    case SYS_open:
        return sys_openat(AT_FDCWD, (const char *)a0, a1, a2);
    case SYS_openat:
        return sys_openat(a0, (const char *)a1, a2, a3);
    case SYS_close:
        return sys_close(a0);
    case SYS_stat:
        return sys_fstatat(AT_FDCWD, (const char *)a0, (struct stat *)a1, 0);
    case SYS_lstat:
        return sys_fstatat(AT_FDCWD, (const char *)a0, (struct stat *)a1,
                           AT_SYMLINK_NOFOLLOW);
    case SYS_fstat:
        return sys_fstat(a0, (struct stat *)a1);
    case SYS_newfstatat:
        return sys_fstatat(a0, (const char *)a1, (struct stat *)a2, a3);
    case SYS_getdents64:
        return sys_getdents64(a0, (void *)a1, a2);
    case SYS_mkdir:
        return sys_mkdirat(AT_FDCWD, (const char *)a0, a1);
    case SYS_mkdirat:
        return sys_mkdirat(a0, (const char *)a1, a2);
    case SYS_rmdir:
        return sys_unlinkat(AT_FDCWD, (const char *)a0, AT_REMOVEDIR);
    case SYS_unlink:
        return sys_unlinkat(AT_FDCWD, (const char *)a0, 0);
    case SYS_unlinkat:
        return sys_unlinkat(a0, (const char *)a1, a2);
    case SYS_access:
        return sys_faccessat(AT_FDCWD, (const char *)a0, a1, 0);
    case SYS_faccessat:
        return sys_faccessat(a0, (const char *)a1, a2, 0);
    case SYS_faccessat2:
        return sys_faccessat(a0, (const char *)a1, a2, a3);
    case SYS_chmod:
        return sys_fchmodat(AT_FDCWD, (const char *)a0, a1, 0);
    case SYS_fchmod:
        return sys_fchmodat(a0, nullptr, a1, 0);
    case SYS_fchmodat:
        return sys_fchmodat(a0, (const char *)a1, a2, 0);
    case SYS_mknod:
        return sys_mknodat(AT_FDCWD, (const char *)a0, a1, a2);
    case SYS_mknodat:
        return sys_mknodat(a0, (const char *)a1, a2, a3);
    case SYS_symlink:
        return sys_symlinkat((const char *)a0, AT_FDCWD, (const char *)a1);
    case SYS_symlinkat:
        return sys_symlinkat((const char *)a0, a1, (const char *)a2);
    case SYS_readlink:
        return sys_readlinkat(AT_FDCWD, (const char *)a0, (char *)a1, a2);
    case SYS_readlinkat:
        return sys_readlinkat(a0, (const char *)a1, (char *)a2, a3);
    case SYS_link:
        return sys_linkat(AT_FDCWD, (const char *)a0, AT_FDCWD,
                          (const char *)a1, 0);
    case SYS_linkat:
        return sys_linkat(a0, (const char *)a1, a2, (const char *)a3, a4);
    case SYS_rename:
        return sys_renameat2(AT_FDCWD, (const char *)a0, AT_FDCWD,
                             (const char *)a1, 0);
    case SYS_renameat:
        return sys_renameat2(a0, (const char *)a1, a2, (const char *)a3, 0);
    case SYS_renameat2:
        return sys_renameat2(a0, (const char *)a1, a2, (const char *)a3, a4);
    case SYS_truncate:
        return sys_truncate((const char *)a0, a1);
    case SYS_ftruncate:
        return sys_ftruncate(a0, a1);
    case SYS_poll:
        return sys_poll((void *)a0, a1, a2);
    case SYS_ppoll:
        return sys_ppoll((void *)a0, a1, (const struct timespec *)a2,
                         (const uint64_t *)a3, a4);
    case SYS_select:
        return sys_select(a0, (void *)a1, (void *)a2, (void *)a3, (void *)a4);
    case SYS_pselect6:
        return sys_pselect6(a0, (void *)a1, (void *)a2, (void *)a3,
                            (const struct timespec *)a4, (const void *)a5);
    case SYS_uname:
        return sys_uname((struct utsname *)a0);
    case SYS_sethostname:
        return sys_sethostname((const char *)a0, a1);
    case SYS_statfs:
        return sys_statfs((const char *)a0, (struct statfs *)a1);
    case SYS_fstatfs:
        return sys_fstatfs(a0, (struct statfs *)a1);
    case SYS_getrlimit:
        return sys_getrlimit(a0, (struct rlimit64 *)a1);
    case SYS_setrlimit:
        return sys_setrlimit(a0, (const struct rlimit64 *)a1);
    case SYS_prlimit64:
        return sys_prlimit64(a0, a1, (const struct rlimit64 *)a2,
                             (struct rlimit64 *)a3);
    case SYS_fchmodat2:
        return sys_fchmodat(a0, (const char *)a1, a2, a3);
    case SYS_chown:
        return sys_fchownat(AT_FDCWD, (const char *)a0, a1, a2, 0);
    case SYS_lchown:
        return sys_fchownat(AT_FDCWD, (const char *)a0, a1, a2,
                            AT_SYMLINK_NOFOLLOW);
    case SYS_fchown:
        return sys_fchownat(a0, nullptr, a1, a2, 0);
    case SYS_fchownat:
        return sys_fchownat(a0, (const char *)a1, a2, a3, a4);
    case SYS_utimensat:
        return sys_utimensat(a0, (const char *)a1, (const struct timespec *)a2,
                             a3);
    case SYS_fcntl:
        return sys_fcntl(a0, a1, a2);
    case SYS_flock:
        return sys_flock(a0, a1);
    case SYS_fsync:
    case SYS_fdatasync:
        return sys_fsync(a0);
    case SYS_mount:
        return sys_mount((const char *)a0, (const char *)a1, (const char *)a2,
                         a3, (const void *)a4);
    case SYS_umount2:
        return sys_umount2((const char *)a0, a1);
    case SYS_reboot:
        return sys_reboot(a0, a1, a2);
    case SYS_sync:
        return sys_sync();
    case SYS_umask:
        return sys_umask(a0);
    case SYS_getuid:
        return sys_getuid();
    case SYS_geteuid:
        return sys_geteuid();
    case SYS_getgid:
        return sys_getgid();
    case SYS_getegid:
        return sys_getegid();
    case SYS_setuid:
        return sys_setuid(a0);
    case SYS_setgid:
        return sys_setgid(a0);
    case SYS_setreuid:
        return sys_setreuid(a0, a1);
    case SYS_setregid:
        return sys_setregid(a0, a1);
    case SYS_setresuid:
        return sys_setresuid(a0, a1, a2);
    case SYS_setresgid:
        return sys_setresgid(a0, a1, a2);
    case SYS_getresuid:
        return sys_getresuid((uid_t *)a0, (uid_t *)a1, (uid_t *)a2);
    case SYS_getresgid:
        return sys_getresgid((gid_t *)a0, (gid_t *)a1, (gid_t *)a2);
    case SYS_getgroups:
        return sys_getgroups(a0, (gid_t *)a1);
    case SYS_setgroups:
        return sys_setgroups(a0, (const gid_t *)a1);
    case SYS_chdir:
        return sys_chdir((const char *)a0);
    case SYS_fchdir:
        return sys_fchdir(a0);
    case SYS_getcwd:
        return sys_getcwd((char *)a0, a1);
    case SYS_lseek:
        return sys_lseek(a0, a1, a2);
    case SYS_msync:
        return sys_msync(a0, a1, a2);
    case SYS_set_robust_list:
        return sys_set_robust_list(a0, a1);
    case SYS_get_robust_list:
        return sys_get_robust_list(a0, (uintptr_t *)a1, (size_t *)a2);
    case SYS_ioctl:
        return sys_ioctl(a0, a1, (void *)a2);
    case SYS_rt_sigaction:
        return sys_rt_sigaction(a0, (const struct sigaction *)a1,
                                (struct sigaction *)a2, a3);
    case SYS_rt_sigprocmask:
        return sys_rt_sigprocmask(a0, (const uint64_t *)a1, (uint64_t *)a2, a3);
    case SYS_rt_sigreturn:
        return sys_rt_sigreturn();
    case SYS_rt_sigpending:
        return sys_rt_sigpending((uint64_t *)a0, a1);
    case SYS_rt_sigsuspend:
        return sys_rt_sigsuspend((const uint64_t *)a0, a1);
    case SYS_rt_sigtimedwait:
        return sys_rt_sigtimedwait((const uint64_t *)a0, (struct siginfo *)a1,
                                   (const void *)a2, a3);
    case SYS_rt_sigqueueinfo:
        return sys_rt_sigqueueinfo(a0, a1, (const struct siginfo *)a2);
    case SYS_sigaltstack:
        return sys_sigaltstack((const struct sigaltstack *)a0,
                               (struct sigaltstack *)a1);
    case SYS_pause:
        return sys_pause();
    case SYS_tkill:
        return sys_tgkill(-1, a0, a1);
    case SYS_tgkill:
        return sys_tgkill(a0, a1, a2);
    case SYS_clock_gettime:
        return sys_clock_gettime(a0, (struct timespec *)a1);
    case SYS_clock_settime:
        return sys_clock_settime(a0, (const struct timespec *)a1);
    case SYS_clock_getres:
        return sys_clock_getres(a0, (struct timespec *)a1);
    case SYS_nanosleep:
        return sys_nanosleep((const struct timespec *)a0,
                             (struct timespec *)a1);
    case SYS_clock_nanosleep:
        return sys_clock_nanosleep(a0, a1, (const struct timespec *)a2,
                                   (struct timespec *)a3);
    case SYS_getitimer:
        return sys_getitimer(a0, (void *)a1);
    case SYS_setitimer:
        return sys_setitimer(a0, (const void *)a1, (void *)a2);
    case SYS_timer_create:
        return sys_timer_create(a0, (const void *)a1, (int *)a2);
    case SYS_timer_settime:
        return sys_timer_settime(a0, a1, (const void *)a2, (void *)a3);
    case SYS_timer_gettime:
        return sys_timer_gettime(a0, (void *)a1);
    case SYS_timer_getoverrun:
        return sys_timer_getoverrun(a0);
    case SYS_timer_delete:
        return sys_timer_delete(a0);
    case SYS_times:
        return sys_times((void *)a0);
    case SYS_getrusage:
        return sys_getrusage(a0, (void *)a1);
    case SYS_kill:
        return sys_kill(a0, a1);
    case SYS_setpgid:
        return proc_setpgid(a0, a1);
    case SYS_setsid:
        return proc_setsid();
    case SYS_getsid:
        return proc_getsid(a0);
    case SYS_getrandom:
        return sys_getrandom((void *)a0, a1, a2);
    case SYS_getpgid:
        return proc_getpgid(a0);
    case SYS_pipe:
        return sys_pipe2((int *)a0, 0);
    case SYS_pipe2:
        return sys_pipe2((int *)a0, a1);
    case SYS_socket:
        return sys_socket(a0, a1, a2);
    case SYS_socketpair:
        return sys_socketpair(a0, a1, a2, (int *)a3);
    case SYS_bind:
        return sys_bind(a0, (const void *)a1, a2);
    case SYS_listen:
        return sys_listen(a0, a1);
    case SYS_accept:
        return sys_accept4(a0, (void *)a1, (uint32_t *)a2, 0);
    case SYS_accept4:
        return sys_accept4(a0, (void *)a1, (uint32_t *)a2, a3);
    case SYS_connect:
        return sys_connect(a0, (const void *)a1, a2);
    case SYS_sendto:
        return sys_sendto(a0, (const void *)a1, a2, a3, (const void *)a4, a5);
    case SYS_recvfrom:
        return sys_recvfrom(a0, (void *)a1, a2, a3, (void *)a4, (uint32_t *)a5);
    case SYS_sendmsg:
        return sys_sendmsg(a0, (const void *)a1, a2);
    case SYS_recvmsg:
        return sys_recvmsg(a0, (void *)a1, a2);
    case SYS_shutdown:
        return sys_shutdown(a0, a1);
    case SYS_getsockname:
        return sys_getsockname(a0, (void *)a1, (uint32_t *)a2);
    case SYS_getpeername:
        return sys_getpeername(a0, (void *)a1, (uint32_t *)a2);
    case SYS_setsockopt:
        return sys_setsockopt(a0, a1, a2, (const void *)a3, a4);
    case SYS_getsockopt:
        return sys_getsockopt(a0, a1, a2, (void *)a3, (uint32_t *)a4);
    case SYS_shmget:
        return sys_shmget(a0, a1, a2);
    case SYS_shmat:
        return sys_shmat(a0, a1, a2);
    case SYS_shmdt:
        return sys_shmdt(a0);
    case SYS_shmctl:
        return sys_shmctl(a0, a1, (void *)a2);
    case SYS_semget:
        return sys_semget(a0, a1, a2);
    case SYS_semop:
        return sys_semtimedop(a0, (const void *)a1, a2, nullptr);
    case SYS_semtimedop:
        return sys_semtimedop(a0, (const void *)a1, a2,
                              (const struct timespec *)a3);
    case SYS_semctl:
        return sys_semctl(a0, a1, a2, a3);
    case SYS_msgget:
        return sys_msgget(a0, a1);
    case SYS_msgsnd:
        return sys_msgsnd(a0, (const void *)a1, a2, a3);
    case SYS_msgrcv:
        return sys_msgrcv(a0, (void *)a1, a2, a3, a4);
    case SYS_msgctl:
        return sys_msgctl(a0, a1, (void *)a2);
    case SYS_mq_open:
        return sys_mq_open((const char *)a0, a1, a2, (const void *)a3);
    case SYS_mq_unlink:
        return sys_mq_unlink((const char *)a0);
    case SYS_mq_timedsend:
        return sys_mq_timedsend(a0, (const void *)a1, a2, a3,
                                (const struct timespec *)a4);
    case SYS_mq_timedreceive:
        return sys_mq_timedreceive(a0, (void *)a1, a2, (unsigned *)a3,
                                   (const struct timespec *)a4);
    case SYS_mq_notify:
        return sys_mq_notify(a0, (const void *)a1);
    case SYS_mq_getsetattr:
        return sys_mq_getsetattr(a0, (const void *)a1, (void *)a2);
    case SYS_dup:
        return sys_dup(a0);
    case SYS_dup2:
        return sys_dup3(a0, a1, 0, true);
    case SYS_dup3:
        return sys_dup3(a0, a1, a2, false);
    case SYS_getpid:
        return sys_getpid();
    case SYS_getppid:
        return sys_getppid();
    case SYS_gettid:
        return sys_gettid();
    case SYS_sched_yield:
        return sys_sched_yield();
    case SYS_clone:
        return sys_clone(a0, a1, (int *)a2, (int *)a3, a4);
    case SYS_futex:
        return sys_futex((uint32_t *)a0, a1, a2, (const void *)a3,
                         (uint32_t *)a4, a5);
    case SYS_set_tid_address:
        return sys_set_tid_address((int *)a0);
    case SYS_arch_prctl:
        return sys_arch_prctl(a0, a1);
    case SYS_fork:
        return proc_fork();
    case SYS_execve:
        return sys_execve((const char *)a0, (const char *const *)a1,
                          (const char *const *)a2);
    case SYS_execveat:
        return sys_execveat(a0, (const char *)a1, (const char *const *)a2,
                            (const char *const *)a3, a4);
    case SYS_sched_setscheduler:
        return sys_sched_setscheduler(a0, a1, (const struct sched_param *)a2,
                                      false);
    case SYS_sched_setparam:
        return sys_sched_setscheduler(a0, 0, (const struct sched_param *)a1,
                                      true);
    case SYS_sched_getscheduler:
        return sys_sched_get(a0, nullptr, 0);
    case SYS_sched_getparam:
        return sys_sched_get(a0, (struct sched_param *)a1, 1);
    case SYS_sched_get_priority_max:
        return sys_sched_get_priority_max(a0);
    case SYS_sched_get_priority_min:
        return sys_sched_get_priority_min(a0);
    case SYS_sched_rr_get_interval:
        return sys_sched_rr_get_interval(a0, (struct timespec *)a1);
    case SYS_sched_setaffinity:
        return sys_sched_affinity(a0, a1, (uint64_t *)a2, true);
    case SYS_sched_getaffinity:
        return sys_sched_affinity(a0, a1, (uint64_t *)a2, false);
    case SYS_getpriority:
        return sys_priority(a0, a1, 0, false);
    case SYS_setpriority:
        return sys_priority(a0, a1, a2, true);
    case SYS_wait4:
        return sys_wait4(a0, (int *)a1, a2, (void *)a3);
    case SYS_waitid:
        return sys_waitid(a0, a1, (struct siginfo *)a2, a3, (void *)a4);
    case SYS_exit:
        sys_exit(a0);
    case SYS_exit_group:
        sys_exit_group(a0);
    default:
        return -ENOSYS;
    }
}
