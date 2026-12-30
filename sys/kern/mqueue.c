#include <stddef.h>
#include <stdint.h>

#include <cred.h>
#include <errno.h>
#include <fd.h>
#include <ipc.h>
#include <kmalloc.h>
#include <kstring.h>
#include <ktime.h>
#include <memcmp.h>
#include <memcpy.h>
#include <memset.h>
#include <proc.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <thread.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

#define MAX_NAME_LEN      255
#define PRIORITY_COUNT    32768
#define MAX_MESSAGE_COUNT 65536
#define MAX_MESSAGE_SIZE  (1 << 20)

#define DEFAULT_MESSAGE_COUNT 10
#define DEFAULT_MESSAGE_SIZE  8192

#define SI_MESGQ        (-3)
#define SIGEV_SIGNAL    0
#define SIGEV_NONE      1
#define SIGEV_THREAD_ID 4

struct k_mq_attr {
    int64_t flags, max_count, max_size, count;
    int64_t pad[4];
};

struct k_sigevent {
    uint64_t value;
    int32_t signo, notify;
    int32_t thread_id, pad[11];
};

struct message {
    struct message *next;
    unsigned priority;
    size_t size;
    char data[];
};

struct registration {
    pid_t pid;
    struct k_sigevent event;
};

struct queue {
    struct queue *next;
    char name[MAX_NAME_LEN + 1];
    int open_count;
    bool is_unlinked;
    uint32_t mode;
    uid_t uid;
    gid_t gid;
    long max_count, max_size;
    long count;
    struct message *messages;
    struct waitq receivers, senders;
    int receiver_count;
    struct registration registration;
};

static struct queue *queues;

static void wake_all(struct waitq *wait_queue) {
    waitq_wakeup_all(wait_queue);
    poll_wakeup();
}

/*
 * Opening and closing
 */

static struct queue *find_queue(const char *name) {
    size_t size = strlen(name) + 1;
    for (struct queue *queue = queues; queue; queue = queue->next) {
        if (memcmp(queue->name, name, size) == 0) {
            return queue;
        }
    }
    return nullptr;
}

static bool is_allowed(const struct queue *queue, uint32_t wanted) {
    const struct cred *cred = &curproc()->cred;
    if (cred->euid == 0) {
        return true;
    }
    uint32_t bits = queue->mode;
    if (cred->euid == queue->uid) {
        bits >>= 6;
    } else if (cred_is_in_group(cred, queue->gid, false)) {
        bits >>= 3;
    }
    return (bits & wanted) == wanted;
}

static void free_queue(struct queue *queue) {
    struct message *message = queue->messages;
    while (message) {
        struct message *next = message->next;
        kfree(message);
        message = next;
    }
    kfree(queue);
}

static long mq_read(struct file *, void *, size_t) { return -EINVAL; }
static long mq_write(struct file *, const void *, size_t) { return -EINVAL; }

static int mq_poll(struct file *file) {
    struct queue *queue = file->data;
    return (queue->count > 0 ? POLLIN : 0) |
           (queue->count < queue->max_count ? POLLOUT : 0);
}

static void mq_close(struct file *file) {
    struct queue *queue = file->data;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    if (queue->registration.pid == curproc()->pid) {
        queue->registration.pid = 0;
    }
    queue->open_count--;
    bool is_unused = queue->open_count == 0 && queue->is_unlinked;
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (is_unused) {
        free_queue(queue);
    }
}

static const struct file_ops mq_ops = {
    .read = mq_read,
    .write = mq_write,
    .poll = mq_poll,
    .close = mq_close,
};

static int copy_name_in(const char *user_name, char name[MAX_NAME_LEN + 1]) {
    long len = copy_string_from_user(name, user_name, MAX_NAME_LEN + 1);
    if (len <= 0) {
        return len < 0 ? len : -EINVAL;
    }
    for (long i = 0; i < len; i++) {
        if (name[i] == '/') {
            return -EINVAL;
        }
    }
    return 0;
}

static int copy_attr_in(const struct k_mq_attr *user_attr,
                        struct k_mq_attr *attr) {
    if (copy_from_user(attr, user_attr, sizeof(*attr)) != 0) {
        return -EFAULT;
    }
    bool is_good = attr->max_count > 0 &&
                   attr->max_count <= MAX_MESSAGE_COUNT && attr->max_size > 0 &&
                   attr->max_size <= MAX_MESSAGE_SIZE;
    return is_good ? 0 : -EINVAL;
}

static struct queue *create_queue(const char *name, long mode,
                                  const struct k_mq_attr *attr) {
    struct queue *queue = kmalloc(sizeof(*queue));
    if (!queue) {
        return nullptr;
    }
    const struct proc *proc = curproc();
    memset(queue, 0, sizeof(*queue));
    memcpy(queue->name, name, strlen(name) + 1);
    queue->mode = mode & 0777 & ~proc->umask;
    queue->uid = proc->cred.euid;
    queue->gid = proc->cred.egid;
    queue->max_count = attr->max_count;
    queue->max_size = attr->max_size;
    waitq_init(&queue->receivers);
    waitq_init(&queue->senders);
    return queue;
}

static uint32_t get_wanted_access(long flags) {
    switch (flags & O_ACCMODE) {
    case O_RDONLY:
        return R_OK;
    case O_WRONLY:
        return W_OK;
    default:
        return R_OK | W_OK;
    }
}

static int open_queue_locked(struct queue *new_queue, long flags,
                             struct queue **opened) {
    struct queue *queue = find_queue(new_queue->name);
    if (queue) {
        if ((flags & O_CREAT) && (flags & O_EXCL)) {
            return -EEXIST;
        }
        if (!is_allowed(queue, get_wanted_access(flags))) {
            return -EACCES;
        }
    } else {
        if (!(flags & O_CREAT)) {
            return -ENOENT;
        }
        queue = new_queue;
        queue->next = queues;
        queues = queue;
    }
    queue->open_count++;
    *opened = queue;
    return 0;
}

long sys_mq_open(const char *user_name, long flags, long mode,
                 const void *user_attr) {
    // Copy in the arguments
    if ((flags & O_ACCMODE) == O_ACCMODE) {
        return -EINVAL;
    }
    char name[MAX_NAME_LEN + 1];
    int err = copy_name_in(user_name, name);
    if (err) {
        return err;
    }
    struct k_mq_attr attr = {.max_count = DEFAULT_MESSAGE_COUNT,
                             .max_size = DEFAULT_MESSAGE_SIZE};
    if ((flags & O_CREAT) && user_attr) {
        err = copy_attr_in(user_attr, &attr);
        if (err) {
            return err;
        }
    }

    // Make a new queue
    struct queue *new_queue = create_queue(name, mode, &attr);
    struct file *file =
        file_create(&mq_ops, flags & (O_ACCMODE | O_NONBLOCK), nullptr);
    if (!new_queue || !file) {
        kfree(new_queue);
        kfree(file);
        return -ENOMEM;
    }

    // Open queue
    struct queue *queue;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    err = open_queue_locked(new_queue, flags, &queue);
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (err || queue != new_queue) {
        kfree(new_queue);
    }
    if (err) {
        kfree(file);
        return err;
    }

    // Give descriptor
    file->data = queue;
    int fd = fd_install(file, 0, FD_CLOEXEC);
    if (fd < 0) {
        file_unref(file);
    }
    return fd;
}

static int unlink_queue_locked(const char *name, struct queue **unlinked) {
    struct queue *queue = find_queue(name);
    if (!queue) {
        return -ENOENT;
    }
    uid_t euid = curproc()->cred.euid;
    if (euid != 0 && euid != queue->uid) {
        return -EACCES;
    }
    struct queue **link = &queues;
    while (*link != queue) {
        link = &(*link)->next;
    }
    *link = queue->next;
    queue->is_unlinked = true;
    *unlinked = queue;
    return 0;
}

long sys_mq_unlink(const char *user_name) {
    char name[MAX_NAME_LEN + 1];
    int err = copy_name_in(user_name, name);
    if (err) {
        return err;
    }

    struct queue *queue;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    err = unlink_queue_locked(name, &queue);
    bool is_unused = !err && queue->open_count == 0;
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (is_unused) {
        free_queue(queue); // else the last mq_close does it
    }
    return err;
}

/*
 * Waiting
 */

static struct file *get_queue_file(long fd) {
    struct file *file = fd_get(fd);
    return file && file->ops == &mq_ops ? file : nullptr;
}

struct time_limit {
    bool is_set;
    uint64_t deadline;
    int err;
};

static int copy_time_limit_in(const struct k_timespec *user_time,
                              struct time_limit *limit) {
    *limit = (struct time_limit){.is_set = user_time};
    if (!user_time) {
        return 0;
    }
    struct k_timespec ts;
    if (copy_from_user(&ts, user_time, sizeof(ts)) != 0) {
        return -EFAULT;
    }
    if (ts.nsec < 0 || ts.nsec >= 1'000'000'000) {
        limit->err = -EINVAL;
        return 0;
    }
    int64_t time_left = ts.sec < 0 ? 0 : timespec_to_ns(ts) - time_get_real();
    limit->deadline =
        time_get_mono() + (uint64_t)(time_left > 0 ? time_left : 0);
    return 0;
}

static int wait_on(struct waitq *wait_queue, const struct file *file,
                   const struct time_limit *limit) {
    if (file->flags & O_NONBLOCK) {
        return -EAGAIN;
    }
    if (!limit->is_set) {
        return waitq_sleep_intr(wait_queue) != 0 ? -ERESTARTSYS : 0;
    }
    return limit->err ? limit->err : sleep_until(wait_queue, limit->deadline);
}

/*
 * Notify
 */

static struct proc *get_registered_locked(struct queue *queue) {
    pid_t pid = queue->registration.pid;
    struct proc *proc = pid ? proc_find_locked(pid) : nullptr;
    if (proc && proc->state == PROC_ALIVE) {
        return proc;
    }
    queue->registration.pid = 0;
    return nullptr;
}

static void notify_locked(struct queue *queue) {
    // Find and drop registration
    struct proc *proc = get_registered_locked(queue);
    if (!proc) {
        return;
    }
    const struct k_sigevent *event = &queue->registration.event;
    queue->registration.pid = 0;

    // Send signal
    const struct proc *sender = curproc();
    struct siginfo info = {.si_signo = event->signo, .si_code = SI_MESGQ};
    info.pid = sender->pid;
    info.uid = sender->cred.ruid;
    info.value = event->value;
    if (event->notify == SIGEV_SIGNAL) {
        signal_send_info_locked(proc, &info);
    } else if (event->notify == SIGEV_THREAD_ID) {
        struct thread *thread = proc_find_thread_locked(event->thread_id);
        if (thread && thread->proc == proc) {
            signal_send_thread_locked(thread, &info);
        }
    }
}

static bool is_good_event(const struct k_sigevent *event) {
    switch (event->notify) {
    case SIGEV_NONE:
        return true;
    case SIGEV_SIGNAL:
    case SIGEV_THREAD_ID:
        return event->signo > 0 && event->signo < NSIG;
    default:
        return false;
    }
}

long sys_mq_notify(long fd, const void *user_event) {
    // Copy event
    struct file *file = get_queue_file(fd);
    if (!file) {
        return -EBADF;
    }
    struct k_sigevent event = {};
    if (user_event) {
        if (copy_from_user(&event, user_event, sizeof(event)) != 0) {
            return -EFAULT;
        }
        if (!is_good_event(&event)) {
            return -EINVAL;
        }
    }

    // Register
    int err = 0;
    pid_t pid = curproc()->pid;
    struct queue *queue = file->data;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    if (!user_event) {
        if (queue->registration.pid == pid) {
            queue->registration.pid = 0;
        }
    } else if (get_registered_locked(queue)) {
        err = -EBUSY;
    } else {
        queue->registration = (struct registration){.pid = pid, .event = event};
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return err;
}

/*
 * Sending and receiving
 */

static struct message *copy_message_in(const void *user_data, size_t size,
                                       unsigned priority, int *err) {
    struct message *message = kmalloc(sizeof(*message) + size);
    if (!message) {
        *err = -ENOMEM;
        return nullptr;
    }
    if (copy_from_user(message->data, user_data, size) != 0) {
        kfree(message);
        *err = -EFAULT;
        return nullptr;
    }
    message->priority = priority;
    message->size = size;
    return message;
}

static void insert_message(struct queue *queue, struct message *message) {
    struct message **link = &queue->messages;
    while (*link && (*link)->priority >= message->priority) {
        link = &(*link)->next;
    }
    message->next = *link;
    *link = message;
    queue->count++;
}

static int send_message_locked(struct file *file, struct message *message,
                               const struct time_limit *limit) {
    // Wait for room
    struct queue *queue = file->data;
    while (queue->count >= queue->max_count) {
        int err = wait_on(&queue->senders, file, limit);
        if (err) {
            return err;
        }
    }

    // Queue it and notify
    insert_message(queue, message);
    if (queue->count == 1 && queue->receiver_count == 0) {
        notify_locked(queue);
    }
    wake_all(&queue->receivers);
    return 0;
}

long sys_mq_timedsend(long fd, const void *user_data, size_t len,
                      unsigned long priority,
                      const struct k_timespec *user_time) {
    // Check arguments
    struct file *file = get_queue_file(fd);
    if (!file || (file->flags & O_ACCMODE) == O_RDONLY) {
        return -EBADF;
    }
    const struct queue *queue = file->data;
    if (len > (size_t)queue->max_size) {
        return -EMSGSIZE;
    }
    if (priority >= PRIORITY_COUNT) {
        return -EINVAL;
    }

    // Copy
    struct time_limit limit;
    int err = copy_time_limit_in(user_time, &limit);
    if (err) {
        return err;
    }
    struct message *message = copy_message_in(user_data, len, priority, &err);
    if (!message) {
        return err;
    }

    // Send
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    err = send_message_locked(file, message, &limit);
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (err) {
        kfree(message);
    }
    return err;
}

static int receive_message_locked(struct file *file,
                                  const struct time_limit *limit,
                                  struct message **message) {
    // Wait for one
    struct queue *queue = file->data;
    while (!queue->messages) {
        queue->receiver_count++;
        int err = wait_on(&queue->receivers, file, limit);
        queue->receiver_count--;
        if (err) {
            return err;
        }
    }

    // Take the first; now there is room
    *message = queue->messages;
    queue->messages = (*message)->next;
    queue->count--;
    wake_all(&queue->senders);
    return 0;
}

long sys_mq_timedreceive(long fd, void *user_data, size_t size,
                         unsigned *user_priority,
                         const struct k_timespec *user_time) {
    // Check the arguments
    struct file *file = get_queue_file(fd);
    if (!file || (file->flags & O_ACCMODE) == O_WRONLY) {
        return -EBADF;
    }
    const struct queue *queue = file->data;
    if (size < (size_t)queue->max_size) {
        return -EMSGSIZE; // whatever the size of the message, as POSIX has it
    }
    struct time_limit limit;
    int err = copy_time_limit_in(user_time, &limit);
    if (err) {
        return err;
    }

    // Receive one
    struct message *message;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    err = receive_message_locked(file, &limit, &message);
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (err) {
        return err;
    }

    // Copy it out
    long result = message->size;
    if (copy_to_user(user_data, message->data, message->size) != 0) {
        result = -EFAULT;
    }
    if (user_priority && copy_to_user(user_priority, &message->priority,
                                      sizeof(message->priority)) != 0) {
        result = -EFAULT;
    }
    kfree(message);
    return result;
}

/*
 * Attributes
 */

long sys_mq_getsetattr(long fd, const void *user_new, void *user_old) {
    struct file *file = get_queue_file(fd);
    if (!file) {
        return -EBADF;
    }
    struct k_mq_attr new_attr;
    if (user_new &&
        copy_from_user(&new_attr, user_new, sizeof(new_attr)) != 0) {
        return -EFAULT;
    }

    // Read them all
    const struct queue *queue = file->data;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct k_mq_attr old_attr = {.flags = file->flags & O_NONBLOCK,
                                 .max_count = queue->max_count,
                                 .max_size = queue->max_size,
                                 .count = queue->count};
    if (user_new) {
        file->flags =
            (file->flags & ~O_NONBLOCK) | (int)(new_attr.flags & O_NONBLOCK);
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return user_old ? copy_to_user(user_old, &old_attr, sizeof(old_attr)) : 0;
}
