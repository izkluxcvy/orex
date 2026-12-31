#pragma once

#include <stddef.h>
#include <stdint.h>

struct file;
struct proc;

#define FD_CLOEXEC 1
#define FD_CLOFORK 2

// The descriptor flags that O_CLOEXEC and O_CLOFORK ask for; SOCK_ has the same
// bits.
static inline int open_to_fd_flags(long oflags) {
    return (oflags & 02000000 ? FD_CLOEXEC : 0) |
           (oflags & 040000000 ? FD_CLOFORK : 0);
}

#define F_DUPFD         0
#define F_GETFD         1
#define F_SETFD         2
#define F_GETFL         3
#define F_SETFL         4
#define F_GETLK         5
#define F_SETLK         6
#define F_SETLKW        7
#define F_SETOWN        8
#define F_GETOWN        9
#define F_SETOWN_EX     15
#define F_GETOWN_EX     16
#define F_OFD_GETLK     36
#define F_OFD_SETLK     37
#define F_OFD_SETLKW    38
#define F_DUPFD_CLOEXEC 1030
#define F_DUPFD_CLOFORK 1100

#define F_OWNER_PID  1
#define F_OWNER_PGRP 2

// One of the buffers that readv and writev are given, as the user has it.
struct iovec {
    void *base;
    size_t len;
};

// Held until the syscall returns, whatever other threads close.
struct file *fd_get(long fd);    // null unless open
struct file *fd_get_io(long fd); // null for O_PATH handles too
struct file *fd_peek(long fd);   // sched_lock held: no reference
void fd_return_borrowed();

// The lowest free descriptor at or above min_fd takes the file's reference.
int fd_install(struct file *file, long min_fd, int fd_flags);

void fd_close_all(struct proc *proc);
void fd_close_on_exec(struct proc *proc);
void fd_fork(struct proc *child, struct proc *parent);

long sys_read(long fd, void *buf, long size);
long sys_write(long fd, const void *buf, long size);
long sys_readv(long fd, const void *user_iov, long count);
long sys_writev(long fd, const void *user_iov, long count);
long sys_pread64(long fd, void *buf, long size, long offset);
long sys_pwrite64(long fd, const void *buf, long size, long offset);
long sys_lseek(long fd, long offset, long whence);
long sys_ioctl(long fd, long req, void *arg);
long sys_fsync(long fd);
long sys_close(long fd);
long sys_dup(long fd);
long sys_dup3(long fd, long new_fd, long flags, bool allow_same);
long sys_fcntl(long fd, long cmd, long arg);
long sys_flock(long fd, long operation);
long sys_pipe2(int *user_fds, long flags);

struct timespec;
long sys_poll(void *user_fds, long fd_count, long timeout_ms);
long sys_ppoll(void *user_fds, long fd_count,
               const struct timespec *user_timeout, const uint64_t *user_mask,
               long set_size);
long sys_select(long fd_limit, void *user_read, void *user_write,
                void *user_except, void *user_timeout);
long sys_pselect6(long fd_limit, void *user_read, void *user_write,
                  void *user_except, const struct timespec *user_timeout,
                  const void *user_mask);
