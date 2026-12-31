#pragma once

#include <stddef.h>
#include <stdint.h>

struct file;
struct iovec;

#define AF_UNSPEC 0
#define AF_UNIX   1
#define AF_INET   2
#define AF_INET6  10

#define SOCK_STREAM    1
#define SOCK_DGRAM     2
#define SOCK_RAW       3
#define SOCK_SEQPACKET 5
#define SOCK_TYPE_MASK 0xf
#define SOCK_NONBLOCK  04000
#define SOCK_CLOEXEC   02000000
#define SOCK_CLOFORK   040000000

#define MSG_OOB       0x1
#define MSG_PEEK      0x2
#define MSG_DONTROUTE 0x4
#define MSG_CTRUNC    0x8
#define MSG_TRUNC     0x20
#define MSG_DONTWAIT  0x40
#define MSG_EOR       0x80
#define MSG_WAITALL   0x100
#define MSG_NOSIGNAL  0x4000

#define SHUT_RD   0
#define SHUT_WR   1
#define SHUT_RDWR 2

#define SOL_SOCKET      1
#define SO_DEBUG        1
#define SO_REUSEADDR    2
#define SO_TYPE         3
#define SO_ERROR        4
#define SO_DONTROUTE    5
#define SO_BROADCAST    6
#define SO_SNDBUF       7
#define SO_RCVBUF       8
#define SO_KEEPALIVE    9
#define SO_OOBINLINE    10
#define SO_LINGER       13
#define SO_REUSEPORT    15
#define SO_PASSCRED     16
#define SO_PEERCRED     17
#define SO_RCVLOWAT     18
#define SO_SNDLOWAT     19
#define SO_RCVTIMEO     20
#define SO_SNDTIMEO     21
#define SO_BINDTODEVICE 25
#define SO_ACCEPTCONN   30
#define SO_PROTOCOL     38
#define SO_DOMAIN       39

#define SOMAXCONN 4096

#define ADDR_MAX         128
#define SOCK_BUF_DEFAULT 212992

struct sockmsg {
    struct iovec *vectors;
    int vector_count;
    size_t len;
    void *addr;
    uint32_t addr_len;
    void *control;
    size_t control_len;
    size_t control_size;
    int flags;
};

struct socket;

struct sock_ops {
    int (*create)(struct socket *sock);
    int (*bind)(struct socket *sock, const void *addr, uint32_t len);
    int (*listen)(struct socket *sock, int backlog);
    int (*accept)(struct socket *listener, struct socket *sock, bool nonblock);
    int (*connect)(struct socket *sock, const void *addr, uint32_t len,
                   bool nonblock);
    int (*pair)(struct socket *first, struct socket *second);
    long (*send)(struct socket *sock, struct sockmsg *msg, int flags,
                 bool nonblock);
    long (*recv)(struct socket *sock, struct sockmsg *msg, int flags,
                 bool nonblock);
    int (*shutdown)(struct socket *sock, int how);
    int (*get_name)(struct socket *sock, void *addr, uint32_t *len,
                    bool of_peer);
    int (*get_option)(struct socket *sock, int level, int name, void *value,
                      uint32_t *len);
    int (*set_option)(struct socket *sock, int level, int name,
                      const void *value, uint32_t len);
    int (*poll)(struct socket *sock);
    long (*count_readable)(struct socket *sock);
    void (*release)(struct socket *sock);
};

struct socket {
    int domain, type, protocol;
    const struct sock_ops *ops;
    void *pcb;
    struct file *file;
    int error;

    // Options
    int recv_buf_size, send_buf_size;
    uint64_t recv_timeout, send_timeout;
    bool lingers;
    int linger_seconds;
    bool reuse_addr, keep_alive, broadcast, oob_inline, pass_cred, debug,
        dont_route;
};

bool file_is_socket(const struct file *file);
long socket_readv(struct file *file, const void *user_iov, long count);
long socket_writev(struct file *file, const void *user_iov, long count);

long sys_socket(long domain, long type, long protocol);
long sys_socketpair(long domain, long type, long protocol, int *user_fds);
long sys_bind(long fd, const void *user_addr, long len);
long sys_listen(long fd, long backlog);
long sys_accept4(long fd, void *user_addr, uint32_t *user_len, long flags);
long sys_connect(long fd, const void *user_addr, long len);
long sys_sendto(long fd, const void *user_data, long len, long flags,
                const void *user_addr, long addr_len);
long sys_recvfrom(long fd, void *user_data, long size, long flags,
                  void *user_addr, uint32_t *user_addr_len);
long sys_sendmsg(long fd, const void *user_msg, long flags);
long sys_recvmsg(long fd, void *user_msg, long flags);
long sys_shutdown(long fd, long how);
long sys_getsockname(long fd, void *user_addr, uint32_t *user_len);
long sys_getpeername(long fd, void *user_addr, uint32_t *user_len);
long sys_setsockopt(long fd, long level, long name, const void *user_value,
                    long len);
long sys_getsockopt(long fd, long level, long name, void *user_value,
                    uint32_t *user_len);
