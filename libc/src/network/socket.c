#include <errno.h>
#include <string.h>
#include <sys/socket.h>

#include "pthread_impl.h"
#include "syscall.h"

int socket(int domain, int type, int protocol) {
    return __check_syscall(__syscall3(SYS_socket, domain, type, protocol));
}

int socketpair(int domain, int type, int protocol, int fds[2]) {
    return __check_syscall(
        __syscall4(SYS_socketpair, domain, type, protocol, (long)fds));
}

int bind(int fd, const struct sockaddr *addr, socklen_t len) {
    return __check_syscall(__syscall3(SYS_bind, fd, (long)addr, len));
}

int listen(int fd, int backlog) {
    return __check_syscall(__syscall2(SYS_listen, fd, backlog));
}

int accept(int fd, struct sockaddr *__restrict addr,
           socklen_t *__restrict len) {
    return __check_syscall(
        __syscall_cp4(SYS_accept4, fd, (long)addr, (long)len, 0));
}

int accept4(int fd, struct sockaddr *__restrict addr, socklen_t *__restrict len,
            int flags) {
    return __check_syscall(
        __syscall_cp4(SYS_accept4, fd, (long)addr, (long)len, flags));
}

int connect(int fd, const struct sockaddr *addr, socklen_t len) {
    return __check_syscall(__syscall_cp3(SYS_connect, fd, (long)addr, len));
}

ssize_t sendto(int fd, const void *buf, size_t n, int flags,
               const struct sockaddr *addr, socklen_t len) {
    return __check_syscall(
        __syscall_cp6(SYS_sendto, fd, (long)buf, n, flags, (long)addr, len));
}

ssize_t send(int fd, const void *buf, size_t n, int flags) {
    return sendto(fd, buf, n, flags, nullptr, 0);
}

ssize_t recvfrom(int fd, void *__restrict buf, size_t n, int flags,
                 struct sockaddr *__restrict addr, socklen_t *__restrict len) {
    return __check_syscall(__syscall_cp6(SYS_recvfrom, fd, (long)buf, n, flags,
                                         (long)addr, (long)len));
}

ssize_t recv(int fd, void *buf, size_t n, int flags) {
    return recvfrom(fd, buf, n, flags, nullptr, nullptr);
}

static int copy_for_kernel(struct msghdr *copy, const struct msghdr *msg) {
    if (msg->msg_iovlen < 0) {
        errno = EMSGSIZE;
        return -1;
    }
    *copy = *msg;
    copy->__pad1 = 0;
    copy->__pad2 = 0;
    return 0;
}

ssize_t sendmsg(int fd, const struct msghdr *msg, int flags) {
    struct msghdr copy;
    if (copy_for_kernel(&copy, msg) < 0) {
        return -1;
    }
    return __check_syscall(__syscall_cp3(SYS_sendmsg, fd, (long)&copy, flags));
}

ssize_t recvmsg(int fd, struct msghdr *msg, int flags) {
    struct msghdr copy;
    if (copy_for_kernel(&copy, msg) < 0) {
        return -1;
    }
    ssize_t len =
        __check_syscall(__syscall_cp3(SYS_recvmsg, fd, (long)&copy, flags));
    if (len >= 0) {
        msg->msg_namelen = copy.msg_namelen;
        msg->msg_controllen = copy.msg_controllen;
        msg->msg_flags = copy.msg_flags;
    }
    return len;
}

int shutdown(int fd, int how) {
    return __check_syscall(__syscall2(SYS_shutdown, fd, how));
}

int getsockname(int fd, struct sockaddr *__restrict addr,
                socklen_t *__restrict len) {
    return __check_syscall(
        __syscall3(SYS_getsockname, fd, (long)addr, (long)len));
}

int getpeername(int fd, struct sockaddr *__restrict addr,
                socklen_t *__restrict len) {
    return __check_syscall(
        __syscall3(SYS_getpeername, fd, (long)addr, (long)len));
}

int setsockopt(int fd, int level, int name, const void *value, socklen_t len) {
    return __check_syscall(
        __syscall5(SYS_setsockopt, fd, level, name, (long)value, len));
}

int getsockopt(int fd, int level, int name, void *__restrict value,
               socklen_t *__restrict len) {
    return __check_syscall(
        __syscall5(SYS_getsockopt, fd, level, name, (long)value, (long)len));
}

int sockatmark(int fd) {
    int type;
    socklen_t len = sizeof type;
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) < 0) {
        return -1;
    }
    return 0;
}
