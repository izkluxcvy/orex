#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <fd.h>
#include <kmalloc.h>
#include <lock.h>
#include <proc.h>
#include <sched.h>
#include <spinlock.h>
#include <uaccess.h>
#include <vfs.h>
#include <waitq.h>

#define F_RDLCK 0
#define F_WRLCK 1
#define F_UNLCK 2

#define END_MAX UINT64_MAX

struct lock {
    struct lock *next;
    void *owner; // struct proc * or struct file *
    int ofd;
    int type;
    uint64_t start, end;
};

struct flock {
    int16_t type, whence;
    int64_t start, len;
    int32_t pid;
    int32_t pad;
};

static struct waitq lock_wq;

static int overlaps(const struct lock *l, uint64_t start, uint64_t end) {
    return l->start <= end && start <= l->end;
}

static struct lock *conflict(struct vnode *vn, void *owner, int type,
                             uint64_t start, uint64_t end) {
    for (struct lock *l = vn->locks; l; l = l->next) {
        if (l->owner != owner && overlaps(l, start, end) &&
            (l->type == F_WRLCK || type == F_WRLCK)) {
            return l;
        }
    }
    return nullptr;
}

static int deadlocks(struct proc *p, struct proc *blocker) {
    for (int hops = 0; blocker && hops < 64; hops++) {
        if (blocker == p) {
            return 1;
        }
        blocker = blocker->lock_blocker;
    }
    return 0;
}

static long range(struct file *f, const struct flock *fl, uint64_t *start,
                  uint64_t *end) {
    int64_t base;
    switch (fl->whence) {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = f->offset;
        break;
    case SEEK_END:
        base = (int64_t)f->vnode->size;
        break;
    default:
        return -EINVAL;
    }
    int64_t s;
    if (__builtin_add_overflow(base, fl->start, &s)) {
        return -EOVERFLOW;
    }
    if (fl->len < 0) {
        if (__builtin_add_overflow(s, fl->len, &s) || s < 0) {
            return -EINVAL;
        }
        *start = (uint64_t)s;
        *end = (uint64_t)(s - fl->len - 1);
        return 0;
    }
    if (s < 0) {
        return -EINVAL;
    }
    *start = (uint64_t)s;
    *end = fl->len ? (uint64_t)s + (uint64_t)fl->len - 1 : END_MAX;
    return *end < *start ? -EOVERFLOW : 0;
}

static void apply(struct vnode *vn, void *p, int ofd, int type, uint64_t start,
                  uint64_t end, struct lock **spare) {
    for (struct lock **pp = &vn->locks; *pp;) {
        struct lock *l = *pp;
        if (l->owner != p || !overlaps(l, start, end)) {
            pp = &l->next;
            continue;
        }
        if (l->start < start && l->end > end) {
            struct lock *right = *spare;
            *spare = right->next;
            *right = (struct lock){l->next, p, ofd, l->type, end + 1, l->end};
            l->end = start - 1;
            l->next = right;
            pp = &right->next;
        } else if (l->start < start) {
            l->end = start - 1;
            pp = &l->next;
        } else if (l->end > end) {
            l->start = end + 1;
            pp = &l->next;
        } else {
            *pp = l->next;
            kfree(l);
        }
    }
    if (type == F_UNLCK) {
        return;
    }
    struct lock *n = *spare;
    *spare = n->next;
    *n = (struct lock){vn->locks, p, ofd, type, start, end};
    vn->locks = n;
    for (struct lock *l = vn->locks->next, **pp = &vn->locks->next; l;
         l = *pp) {
        if (l->owner == p && l->type == type &&
            (l->end == END_MAX || l->end + 1 >= n->start) &&
            (n->end == END_MAX || n->end + 1 >= l->start)) {
            n->start = l->start < n->start ? l->start : n->start;
            n->end = l->end > n->end ? l->end : n->end;
            *pp = l->next;
            kfree(l);
            continue;
        }
        pp = &l->next;
    }
}

static long lock_do(struct file *f, long cmd, struct flock *fl, int ofd) {
    struct vnode *vn = f->vnode;
    uint64_t start, end;
    long err = range(f, fl, &start, &end);
    if (err) {
        return err;
    }
    struct proc *p = curproc();
    void *owner = ofd ? (void *)f : (void *)p;
    struct lock *spare = nullptr;
    for (int i = 0; cmd != F_GETLK && i < 2; i++) {
        struct lock *l = kmalloc(sizeof(*l));
        if (!l) {
            err = -ENOLCK;
            break;
        }
        l->next = spare;
        spare = l;
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    while (!err) {
        struct lock *c = fl->type == F_UNLCK
                             ? nullptr
                             : conflict(vn, owner, fl->type, start, end);
        if (cmd == F_GETLK) {
            if (c) {
                *fl = (struct flock){
                    .type = (int16_t)c->type,
                    .whence = SEEK_SET,
                    .start = (int64_t)c->start,
                    .len = c->end == END_MAX ? 0
                                             : (int64_t)(c->end - c->start + 1),
                    .pid = c->ofd ? -1 : ((struct proc *)c->owner)->pid};
            } else {
                fl->type = F_UNLCK;
            }
            break;
        }
        if (!c) {
            apply(vn, owner, ofd, fl->type, start, end, &spare);
            waitq_wakeup_all(&lock_wq);
            break;
        }
        if (cmd == F_SETLK) {
            err = -EAGAIN;
        } else if (!ofd && !c->ofd && deadlocks(p, c->owner)) {
            err = -EDEADLK;
        } else {
            p->lock_blocker = ofd || c->ofd ? nullptr : c->owner;
            err = waitq_sleep_intr(&lock_wq) ? -ERESTARTSYS : 0;
            p->lock_blocker = nullptr;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    while (spare) {
        struct lock *l = spare;
        spare = l->next;
        kfree(l);
    }
    return err;
}

long lock_fcntl(struct file *f, long cmd, struct flock *ufl) {
    struct flock fl;
    struct vnode *vn = f->vnode;
    if (copy_from_user(&fl, ufl, sizeof(fl)) != 0) {
        return -EFAULT;
    }
    if (!vn || !S_ISREG(vn->mode)) {
        return -EINVAL;
    }
    if (fl.type != F_RDLCK && fl.type != F_WRLCK && fl.type != F_UNLCK) {
        return -EINVAL;
    }
    int ofd = cmd == F_OFD_GETLK || cmd == F_OFD_SETLK || cmd == F_OFD_SETLKW;
    if (ofd) {
        if (fl.pid != 0) {
            return -EINVAL;
        }
        cmd = cmd == F_OFD_GETLK   ? F_GETLK
              : cmd == F_OFD_SETLK ? F_SETLK
                                   : F_SETLKW;
    }
    int acc = f->flags & O_ACCMODE;
    if (cmd != F_GETLK && ((fl.type == F_RDLCK && acc == O_WRONLY) ||
                           (fl.type == F_WRLCK && acc == O_RDONLY))) {
        return -EBADF;
    }
    long err = lock_do(f, cmd, &fl, ofd);
    if (!err && cmd == F_GETLK && copy_to_user(ufl, &fl, sizeof(fl)) != 0) {
        err = -EFAULT;
    }
    return err;
}

#define LOCK_SH 1
#define LOCK_EX 2
#define LOCK_NB 4
#define LOCK_UN 8

long lock_flock(struct file *f, int op) {
    if (!f->vnode || !S_ISREG(f->vnode->mode)) {
        return -EINVAL;
    }
    int type = op & LOCK_UN   ? F_UNLCK
               : op & LOCK_EX ? F_WRLCK
               : op & LOCK_SH ? F_RDLCK
                              : -1;
    if (type < 0) {
        return -EINVAL;
    }
    struct flock fl = {.type = (int16_t)type, .whence = SEEK_SET};
    return lock_do(f, op & LOCK_NB ? F_SETLK : F_SETLKW, &fl, 1);
}

static void release(void *owner, struct vnode *vn) {
    struct lock *gone = nullptr;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (struct lock **pp = &vn->locks; *pp;) {
        struct lock *l = *pp;
        if (l->owner == owner) {
            *pp = l->next;
            l->next = gone;
            gone = l;
        } else {
            pp = &l->next;
        }
    }
    if (gone) {
        waitq_wakeup_all(&lock_wq);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    while (gone) {
        struct lock *l = gone;
        gone = l->next;
        kfree(l);
    }
}

void lock_release(struct proc *p, struct vnode *vn) { release(p, vn); }
void lock_release_ofd(struct file *f) { release(f, f->vnode); }
