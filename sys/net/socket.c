#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memcpy.h>
#include <memset.h>
#include <proc.h>
#include <sched.h>
#include <signal.h>
#include <socket.h>
#include <spinlock.h>
#include <uaccess.h>
#include <vfs.h>

#define MAX_VECTOR_COUNT 1024
#define MAX_CONTROL_LEN  4096
#define MAX_OPTION_SIZE  256
#define MIN_BUF_SIZE     2048
#define MAX_BUF_SIZE     (16 << 20)

#define SOCK_FLAGS (SOCK_NONBLOCK | SOCK_CLOEXEC | SOCK_CLOFORK)

#define FIONREAD 0x541b
#define FIONBIO  0x5421

/*
 * File operations
 */

static bool is_nonblocking(const struct file *file, int flags) {
    return (file->flags & O_NONBLOCK) || (flags & MSG_DONTWAIT);
}

static long receive(struct file *file, struct sockmsg *msg, int flags) {
    struct socket *sock = file->data;
    return sock->ops->recv(sock, msg, flags, is_nonblocking(file, flags));
}

static long send(struct file *file, struct sockmsg *msg, int flags) {
    struct socket *sock = file->data;
    return sock->ops->send(sock, msg, flags, is_nonblocking(file, flags));
}

static long sock_read(struct file *file, void *user_data, size_t size) {
    struct iovec vector = {user_data, size};
    struct sockmsg msg = {.vectors = &vector, .vector_count = 1, .len = size};
    return receive(file, &msg, 0);
}

static long sock_write(struct file *file, const void *user_data, size_t len) {
    struct iovec vector = {(void *)user_data, len};
    struct sockmsg msg = {.vectors = &vector, .vector_count = 1, .len = len};
    return send(file, &msg, 0);
}

static int sock_poll(struct file *file) {
    struct socket *sock = file->data;
    return sock->ops->poll(sock) | (sock->error ? POLLERR : 0);
}

static long tell_readable(struct socket *sock, int *user_count) {
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    int count = sock->ops->count_readable(sock);
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return copy_to_user(user_count, &count, sizeof(count));
}

static long set_nonblocking(struct file *file, const int *user_on) {
    int on;
    if (copy_from_user(&on, user_on, sizeof(on)) != 0) {
        return -EFAULT;
    }
    file->flags = on ? file->flags | O_NONBLOCK : file->flags & ~O_NONBLOCK;
    return 0;
}

static long sock_ioctl(struct file *file, unsigned long request,
                       void *user_arg) {
    struct socket *sock = file->data;
    switch (request) {
    case FIONREAD:
        return tell_readable(sock, user_arg);
    case FIONBIO:
        return set_nonblocking(file, user_arg);
    }
    return -ENOTTY;
}

static void sock_close(struct file *file) {
    struct socket *sock = file->data;
    sock->ops->release(sock);
    kfree(sock);
}

static const struct file_ops socket_file_ops = {
    .read = sock_read,
    .write = sock_write,
    .ioctl = sock_ioctl,
    .poll = sock_poll,
    .close = sock_close,
};

bool file_is_socket(const struct file *file) {
    return file->ops == &socket_file_ops;
}

static struct file *get_socket_file(long fd, int *err) {
    struct file *file = fd_get(fd);
    if (file && file_is_socket(file)) {
        return file;
    }
    *err = file ? -ENOTSOCK : -EBADF;
    return nullptr;
}

static struct socket *get_socket(long fd, int *err) {
    struct file *file = get_socket_file(fd, err);
    return file ? file->data : nullptr;
}

/*
 * Making sockets
 */

static const struct sock_ops *get_family_ops(long domain) {
    switch (domain) {
    default:
        return nullptr;
    }
}

static void drop_socket(struct socket *sock) {
    sock->ops->release(sock);
    kfree(sock);
}

static struct file *create_socket_file(struct socket *sock, long type) {
    struct file *file = file_create(&socket_file_ops,
                                    O_RDWR | (int)(type & SOCK_NONBLOCK), sock);
    if (!file) {
        drop_socket(sock);
        return nullptr;
    }
    sock->file = file;
    return file;
}

static int create_socket(long domain, long type, long protocol,
                         struct file **file) {
    // Check arguments
    if (type & ~(long)(SOCK_TYPE_MASK | SOCK_FLAGS)) {
        return -EINVAL;
    }
    const struct sock_ops *ops = get_family_ops(domain);
    if (!ops) {
        return -EAFNOSUPPORT;
    }

    // Make the socket
    struct socket *sock = kmalloc(sizeof(*sock));
    if (!sock) {
        return -ENOMEM;
    }
    *sock = (struct socket){
        .domain = domain,
        .type = type & SOCK_TYPE_MASK,
        .protocol = protocol,
        .ops = ops,
        .recv_buf_size = SOCK_BUF_DEFAULT,
        .send_buf_size = SOCK_BUF_DEFAULT,
    };
    int err = ops->create(sock);
    if (err) {
        kfree(sock);
        return err;
    }

    // Make file
    *file = create_socket_file(sock, type);
    return *file ? 0 : -ENOMEM;
}

static int install_or_drop(struct file *file, long flags) {
    int fd = fd_install(file, 0, open_to_fd_flags(flags));
    if (fd < 0) {
        file_unref(file);
    }
    return fd;
}

long sys_socket(long domain, long type, long protocol) {
    struct file *file;
    int err = create_socket(domain, type, protocol, &file);
    return err ? err : install_or_drop(file, type);
}

static int create_pair(long domain, long type, long protocol,
                       struct file *files[2]) {
    // Make two
    int err = create_socket(domain, type, protocol, &files[0]);
    if (err) {
        return err;
    }
    err = create_socket(domain, type, protocol, &files[1]);
    if (err) {
        file_unref(files[0]);
        return err;
    }

    // Pair
    struct socket *first = files[0]->data;
    err = -EOPNOTSUPP;
    if (first->ops->pair) {
        err = first->ops->pair(first, files[1]->data);
    }
    if (err) {
        file_unref(files[0]);
        file_unref(files[1]);
    }
    return err;
}

long sys_socketpair(long domain, long type, long protocol, int *user_fds) {
    struct file *files[2];
    int err = create_pair(domain, type, protocol, files);
    if (err) {
        return err;
    }

    // Give descriptors
    int fds[2];
    fds[0] = install_or_drop(files[0], type);
    if (fds[0] < 0) {
        file_unref(files[1]);
        return fds[0];
    }
    fds[1] = install_or_drop(files[1], type);
    if (fds[1] < 0) {
        sys_close(fds[0]);
        return fds[1];
    }

    // Copy
    if (copy_to_user(user_fds, fds, sizeof(fds)) != 0) {
        sys_close(fds[0]);
        sys_close(fds[1]);
        return -EFAULT;
    }
    return 0;
}

/*
 * Address and connection
 */

static int copy_addr_in(char addr[ADDR_MAX], const void *user_addr, long len) {
    if (len < 0 || len > ADDR_MAX) {
        return -EINVAL;
    }
    return copy_from_user(addr, user_addr, len);
}

static int copy_addr_out(void *user_addr, uint32_t *user_len, const char *addr,
                         uint32_t len) {
    // Read user's length
    if (!user_addr || !user_len) {
        return 0;
    }
    int32_t size;
    if (copy_from_user(&size, user_len, sizeof(size)) != 0) {
        return -EFAULT;
    }
    if (size < 0) {
        return -EINVAL;
    }

    // Copy out
    uint32_t count = (uint32_t)size < len ? (uint32_t)size : len;
    if (copy_to_user(user_addr, addr, count) != 0) {
        return -EFAULT;
    }
    return copy_to_user(user_len, &len, sizeof(len));
}

long sys_bind(long fd, const void *user_addr, long len) {
    int err;
    struct socket *sock = get_socket(fd, &err);
    if (!sock) {
        return err;
    }
    char addr[ADDR_MAX];
    err = copy_addr_in(addr, user_addr, len);
    return err ? err : sock->ops->bind(sock, addr, len);
}

long sys_listen(long fd, long backlog) {
    int err;
    struct socket *sock = get_socket(fd, &err);
    if (!sock) {
        return err;
    }
    if (backlog < 0 || backlog > SOMAXCONN) {
        backlog = SOMAXCONN;
    }
    return sock->ops->listen(sock, backlog);
}

long sys_connect(long fd, const void *user_addr, long len) {
    int err;
    struct file *file = get_socket_file(fd, &err);
    if (!file) {
        return err;
    }
    char addr[ADDR_MAX];
    err = copy_addr_in(addr, user_addr, len);
    if (err) {
        return err;
    }
    struct socket *sock = file->data;
    return sock->ops->connect(sock, addr, len, is_nonblocking(file, 0));
}

static int accept_connection(struct file *listener_file, long flags,
                             struct file **file) {
    // Make a new socket
    struct socket *listener = listener_file->data;
    struct socket *sock = kmalloc(sizeof(*sock));
    if (!sock) {
        return -ENOMEM;
    }
    *sock = *listener;
    sock->pcb = nullptr;
    sock->error = 0;

    // Wait for a connection
    int err =
        listener->ops->accept(listener, sock, is_nonblocking(listener_file, 0));
    if (err) {
        kfree(sock);
        return err;
    }
    *file = create_socket_file(sock, flags);
    return *file ? 0 : -ENOMEM;
}

static void get_peer_name(struct socket *sock, char addr[ADDR_MAX],
                          uint32_t *len) {
    *len = ADDR_MAX;
    if (sock->ops->get_name(sock, addr, len, true) != 0) {
        uint16_t family = sock->domain;
        memcpy(addr, &family, sizeof(family));
        *len = sizeof(family);
    }
}

long sys_accept4(long fd, void *user_addr, uint32_t *user_len, long flags) {
    // Accept
    if (flags & ~(long)SOCK_FLAGS) {
        return -EINVAL;
    }
    int err;
    struct file *listener_file = get_socket_file(fd, &err);
    if (!listener_file) {
        return err;
    }
    struct file *file;
    err = accept_connection(listener_file, flags, &file);
    if (err) {
        return err;
    }

    // Ask who it is
    char addr[ADDR_MAX];
    uint32_t len;
    get_peer_name(file->data, addr, &len);

    // Give descriptor
    int new_fd = install_or_drop(file, flags);
    if (new_fd < 0) {
        return new_fd;
    }
    err = copy_addr_out(user_addr, user_len, addr, len);
    if (err) {
        sys_close(new_fd);
        return err;
    }
    return new_fd;
}

long sys_shutdown(long fd, long how) {
    int err;
    struct socket *sock = get_socket(fd, &err);
    if (!sock) {
        return err;
    }
    if (how != SHUT_RD && how != SHUT_WR && how != SHUT_RDWR) {
        return -EINVAL;
    }
    return sock->ops->shutdown(sock, how);
}

static long copy_name_out(long fd, void *user_addr, uint32_t *user_len,
                          bool of_peer) {
    int err;
    struct socket *sock = get_socket(fd, &err);
    if (!sock) {
        return err;
    }
    char addr[ADDR_MAX];
    uint32_t len = sizeof(addr);
    err = sock->ops->get_name(sock, addr, &len, of_peer);
    return err ? err : copy_addr_out(user_addr, user_len, addr, len);
}

long sys_getsockname(long fd, void *user_addr, uint32_t *user_len) {
    return copy_name_out(fd, user_addr, user_len, false);
}

long sys_getpeername(long fd, void *user_addr, uint32_t *user_len) {
    return copy_name_out(fd, user_addr, user_len, true);
}

/*
 * Sending and receiving
 */

static long send_to_fd(long fd, struct sockmsg *msg, long flags) {
    int err;
    struct file *file = get_socket_file(fd, &err);
    if (!file) {
        return err;
    }
    if (flags & MSG_OOB) {
        return -EOPNOTSUPP;
    }
    long result = send(file, msg, flags);
    if (result == -EPIPE && !(flags & MSG_NOSIGNAL)) {
        signal_send(curproc(), SIGPIPE);
    }
    return result;
}

static long receive_from_fd(long fd, struct sockmsg *msg, long flags) {
    int err;
    struct file *file = get_socket_file(fd, &err);
    if (!file) {
        return err;
    }
    return flags & MSG_OOB ? -EOPNOTSUPP : receive(file, msg, flags);
}

long sys_sendto(long fd, const void *user_data, long len, long flags,
                const void *user_addr, long addr_len) {
    if (len < 0) {
        return -EINVAL;
    }

    // Make message
    struct iovec vector = {(void *)user_data, len};
    struct sockmsg msg = {.vectors = &vector, .vector_count = 1, .len = len};
    char addr[ADDR_MAX];
    if (user_addr) {
        int err = copy_addr_in(addr, user_addr, addr_len);
        if (err) {
            return err;
        }
        msg.addr = addr;
        msg.addr_len = addr_len;
    }

    // Send
    return send_to_fd(fd, &msg, flags);
}

long sys_recvfrom(long fd, void *user_data, long size, long flags,
                  void *user_addr, uint32_t *user_addr_len) {
    if (size < 0) {
        return -EINVAL;
    }

    // Make message
    struct iovec vector = {user_data, size};
    struct sockmsg msg = {.vectors = &vector, .vector_count = 1, .len = size};
    char addr[ADDR_MAX];
    if (user_addr) {
        msg.addr = addr;
    }

    // Receive
    long result = receive_from_fd(fd, &msg, flags);
    if (result < 0 || !user_addr) {
        return result;
    }
    int err = copy_addr_out(user_addr, user_addr_len, addr, msg.addr_len);
    return err ? err : result;
}

struct msghdr {
    void *addr;
    uint32_t addr_len, pad0;
    void *iov;
    uint64_t iov_count;
    void *control;
    uint64_t control_len;
    int32_t flags, pad1;
};

static int sum_vectors(const struct iovec *vectors, int count, size_t *total) {
    *total = 0;
    for (int i = 0; i < count; i++) {
        if (vectors[i].len > (size_t)INT64_MAX - *total) {
            return -EINVAL;
        }
        *total += vectors[i].len;
    }
    return 0;
}

static int copy_vectors_in(struct sockmsg *msg, const void *user_iov,
                           uint64_t count) {
    if (count == 0) {
        return 0;
    }
    if (count > MAX_VECTOR_COUNT) {
        return -EMSGSIZE;
    }
    size_t size = count * sizeof(msg->vectors[0]);
    msg->vectors = kmalloc(size);
    if (!msg->vectors) {
        return -ENOMEM;
    }
    if (copy_from_user(msg->vectors, user_iov, size) != 0) {
        return -EFAULT;
    }
    msg->vector_count = count;
    return sum_vectors(msg->vectors, count, &msg->len);
}

static void free_message(struct sockmsg *msg) {
    kfree(msg->vectors);
    kfree(msg->control);
}

static int copy_control_in(struct sockmsg *msg, const void *user_control,
                           uint64_t len) {
    if (len == 0) {
        return 0;
    }
    if (len > MAX_CONTROL_LEN) {
        return -ENOBUFS;
    }
    msg->control = kmalloc(len);
    if (!msg->control) {
        return -ENOMEM;
    }
    msg->control_len = len;
    return copy_from_user(msg->control, user_control, len);
}

static int copy_message_in(struct sockmsg *msg, const struct msghdr *header) {
    int err = copy_vectors_in(msg, header->iov, header->iov_count);
    if (err) {
        return err;
    }
    if (header->addr && header->addr_len > 0) {
        err = copy_addr_in(msg->addr, header->addr, header->addr_len);
        if (err) {
            return err;
        }
        msg->addr_len = header->addr_len;
    } else {
        msg->addr = nullptr;
    }
    return copy_control_in(msg, header->control, header->control_len);
}

long sys_sendmsg(long fd, const void *user_msg, long flags) {
    struct msghdr header;
    if (copy_from_user(&header, user_msg, sizeof(header)) != 0) {
        return -EFAULT;
    }
    char addr[ADDR_MAX];
    struct sockmsg msg = {.addr = addr};
    long result = copy_message_in(&msg, &header);
    if (result == 0) {
        result = send_to_fd(fd, &msg, flags);
    }
    free_message(&msg);
    return result;
}

static int prepare_to_receive(struct sockmsg *msg,
                              const struct msghdr *header) {
    int err = copy_vectors_in(msg, header->iov, header->iov_count);
    if (err) {
        return err;
    }
    if (!header->addr) {
        msg->addr = nullptr;
    }
    if (header->control && header->control_len > 0) {
        size_t wanted = header->control_len;
        msg->control_size = wanted < MAX_CONTROL_LEN ? wanted : MAX_CONTROL_LEN;
        msg->control = kmalloc(msg->control_size);
        if (!msg->control) {
            return -ENOMEM;
        }
        memset(msg->control, 0,
               msg->control_size); // its gaps go to the user too
    }
    return 0;
}

static int copy_message_out(void *user_msg, struct msghdr *header,
                            const struct sockmsg *msg) {
    uint32_t count =
        msg->addr_len < header->addr_len ? msg->addr_len : header->addr_len;
    if (count > 0 && copy_to_user(header->addr, msg->addr, count) != 0) {
        return -EFAULT;
    }
    if (msg->control_len > 0 &&
        copy_to_user(header->control, msg->control, msg->control_len) != 0) {
        return -EFAULT;
    }
    header->addr_len = msg->addr_len;
    header->control_len = msg->control_len;
    header->flags = msg->flags;
    return copy_to_user(user_msg, header, sizeof(*header));
}

long sys_recvmsg(long fd, void *user_msg, long flags) {
    // Make room
    struct msghdr header;
    if (copy_from_user(&header, user_msg, sizeof(header)) != 0) {
        return -EFAULT;
    }
    char addr[ADDR_MAX];
    struct sockmsg msg = {.addr = addr};
    long result = prepare_to_receive(&msg, &header);

    // Receive, and copy out
    if (result == 0) {
        result = receive_from_fd(fd, &msg, flags);
    }
    if (result >= 0) {
        int err = copy_message_out(user_msg, &header, &msg);
        result = err ? err : result;
    }
    free_message(&msg);
    return result;
}

long socket_readv(struct file *file, const void *user_iov, long count) {
    struct sockmsg msg = {};
    long result = copy_vectors_in(&msg, user_iov, count);
    if (result == 0) {
        result = receive(file, &msg, 0);
    }
    free_message(&msg);
    return result;
}

long socket_writev(struct file *file, const void *user_iov, long count) {
    struct sockmsg msg = {};
    long result = copy_vectors_in(&msg, user_iov, count);
    if (result == 0) {
        result = send(file, &msg, 0);
    }
    free_message(&msg);
    return result;
}

/*
 * Options
 */

struct linger {
    int32_t is_on, seconds;
};

static int set_timeout(uint64_t *timeout, const char *value, size_t len) {
    struct timeval time;
    if (len < sizeof(time)) {
        return -EINVAL;
    }
    memcpy(&time, value, sizeof(time));
    if (time.sec < 0 || time.usec < 0 || time.usec >= 1000000) {
        return -EDOM;
    }
    *timeout = timespec_to_ns((struct timespec){time.sec, time.usec * 1000});
    return 0;
}

static int set_linger(struct socket *sock, const char *value, size_t len) {
    struct linger linger;
    if (len < sizeof(linger)) {
        return -EINVAL;
    }
    memcpy(&linger, value, sizeof(linger));
    sock->lingers = linger.is_on;
    sock->linger_seconds = linger.seconds;
    return 0;
}

static int choose_buf_size(int wanted) {
    if (wanted < MIN_BUF_SIZE / 2) {
        return MIN_BUF_SIZE;
    }
    return wanted > MAX_BUF_SIZE / 2 ? MAX_BUF_SIZE : 2 * wanted;
}

static int set_int_option(struct socket *sock, int name, int value) {
    switch (name) {
    case SO_REUSEADDR:
        sock->reuse_addr = value;
        return 0;
    case SO_KEEPALIVE:
        sock->keep_alive = value;
        return 0;
    case SO_BROADCAST:
        sock->broadcast = value;
        return 0;
    case SO_OOBINLINE:
        sock->oob_inline = value;
        return 0;
    case SO_PASSCRED:
        sock->pass_cred = value;
        return 0;
    case SO_DEBUG:
        sock->debug = value;
        return 0;
    case SO_DONTROUTE:
        sock->dont_route = value;
        return 0;
    case SO_RCVBUF:
        sock->recv_buf_size = choose_buf_size(value);
        return 0;
    case SO_SNDBUF:
        sock->send_buf_size = choose_buf_size(value);
        return 0;
    case SO_RCVLOWAT:
    case SO_SNDLOWAT:
        return value == 1 ? 0 : -ENOPROTOOPT; // 1 is all there is
    }
    return -ENOPROTOOPT;
}

static bool is_for_family(int name) {
    switch (name) {
    case SO_KEEPALIVE:
    case SO_REUSEPORT:
    case SO_BINDTODEVICE:
    case SO_PEERCRED:
    case SO_ACCEPTCONN:
        return true;
    default:
        return false;
    }
}

static int set_family_option(struct socket *sock, int level, int name,
                             const char *value, size_t len) {
    if (!sock->ops->set_option) {
        return -ENOPROTOOPT;
    }
    return sock->ops->set_option(sock, level, name, value, len);
}

static int set_socket_option(struct socket *sock, int name, const char *value,
                             size_t len) {
    // Set those whose value is not an int
    switch (name) {
    case SO_RCVTIMEO:
        return set_timeout(&sock->recv_timeout, value, len);
    case SO_SNDTIMEO:
        return set_timeout(&sock->send_timeout, value, len);
    case SO_LINGER:
        return set_linger(sock, value, len);
    case SO_BINDTODEVICE:
        return set_family_option(sock, SOL_SOCKET, name, value, len); // a name
    }

    // Set the others here, or in the family, or in both
    int number;
    if (len < sizeof(number)) {
        return -EINVAL;
    }
    memcpy(&number, value, sizeof(number));
    int err = set_int_option(sock, name, number);
    if (is_for_family(name) && sock->ops->set_option) {
        err = set_family_option(sock, SOL_SOCKET, name, value, len);
    }
    return err;
}

long sys_setsockopt(long fd, long level, long name, const void *user_value,
                    long len) {
    // Copy the value in
    int err;
    struct socket *sock = get_socket(fd, &err);
    if (!sock) {
        return err;
    }
    char value[MAX_OPTION_SIZE];
    if (len < 0 || len > MAX_OPTION_SIZE) {
        return -EINVAL;
    }
    if (copy_from_user(value, user_value, len) != 0) {
        return -EFAULT;
    }

    // Set it here, or ask the family
    if (level == SOL_SOCKET) {
        return set_socket_option(sock, name, value, len);
    }
    return set_family_option(sock, level, name, value, len);
}

static int take_error(struct socket *sock) {
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    int error = sock->error;
    sock->error = 0;
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return error;
}

static int get_int_option(struct socket *sock, int name, int *value) {
    switch (name) {
    case SO_TYPE:
        *value = sock->type;
        return 0;
    case SO_DOMAIN:
        *value = sock->domain;
        return 0;
    case SO_PROTOCOL:
        *value = sock->protocol;
        return 0;
    case SO_ERROR:
        *value = take_error(sock);
        return 0;
    case SO_RCVBUF:
        *value = sock->recv_buf_size;
        return 0;
    case SO_SNDBUF:
        *value = sock->send_buf_size;
        return 0;
    case SO_REUSEADDR:
        *value = sock->reuse_addr;
        return 0;
    case SO_KEEPALIVE:
        *value = sock->keep_alive;
        return 0;
    case SO_BROADCAST:
        *value = sock->broadcast;
        return 0;
    case SO_OOBINLINE:
        *value = sock->oob_inline;
        return 0;
    case SO_PASSCRED:
        *value = sock->pass_cred;
        return 0;
    case SO_DEBUG:
        *value = sock->debug;
        return 0;
    case SO_DONTROUTE:
        *value = sock->dont_route;
        return 0;
    case SO_RCVLOWAT:
    case SO_SNDLOWAT:
        *value = 1;
        return 0;
    default:
        return -ENOPROTOOPT;
    }
}

// Put a value of size bytes, and its length.
static void put_value(char *value, uint32_t *len, const void *src,
                      uint32_t size) {
    memcpy(value, src, size);
    *len = size;
}

static void put_timeout(char *value, uint32_t *len, uint64_t timeout) {
    constexpr uint64_t ns_per_sec = 1000000000;
    struct timeval time = {timeout / ns_per_sec, timeout % ns_per_sec / 1000};
    put_value(value, len, &time, sizeof(time));
}

static int get_socket_option(struct socket *sock, int name, char *value,
                             uint32_t *len) {
    switch (name) {
    case SO_RCVTIMEO:
        put_timeout(value, len, sock->recv_timeout);
        return 0;
    case SO_SNDTIMEO:
        put_timeout(value, len, sock->send_timeout);
        return 0;
    case SO_LINGER: {
        struct linger linger = {sock->lingers, sock->linger_seconds};
        put_value(value, len, &linger, sizeof(linger));
        return 0;
    }
    }
    int number;
    int err = get_int_option(sock, name, &number);
    if (!err) {
        put_value(value, len, &number, sizeof(number));
    } else if (is_for_family(name)) {
        err = sock->ops->get_option(sock, SOL_SOCKET, name, value, len);
    }
    return err;
}

long sys_getsockopt(long fd, long level, long name, void *user_value,
                    uint32_t *user_len) {
    // Read how much fits
    int err;
    struct socket *sock = get_socket(fd, &err);
    if (!sock) {
        return err;
    }
    int32_t size;
    if (copy_from_user(&size, user_len, sizeof(size)) != 0) {
        return -EFAULT;
    }
    if (size < 0) {
        return -EINVAL;
    }

    // Get the value, here or from the family
    char value[MAX_OPTION_SIZE];
    uint32_t len = sizeof(value);
    err = level == SOL_SOCKET
              ? get_socket_option(sock, name, value, &len)
              : sock->ops->get_option(sock, level, name, value, &len);
    if (err) {
        return err;
    }

    // Copy out as much as fits, and how much that was
    uint32_t count = (uint32_t)size < len ? (uint32_t)size : len;
    if (copy_to_user(user_value, value, count) != 0) {
        return -EFAULT;
    }
    return copy_to_user(user_len, &count, sizeof(count));
}
