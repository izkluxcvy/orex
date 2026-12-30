#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <exec.h>
#include <fd.h>
#include <futex.h>
#include <ipc.h>
#include <kmalloc.h>
#include <memcpy.h>
#include <memset.h>
#include <proc.h>
#include <sched.h>
#include <signal.h>
#include <spinlock.h>
#include <thread.h>
#include <tty.h>
#include <uaccess.h>
#include <vfs.h>
#include <vm.h>
#include <waitq.h>

#include "pmap.h"
#include "user.h"

struct proc proc0 = {.name = "kernel", .umask = 022};
static pid_t next_pid = 1;
static struct proc *initproc;
struct proc *proc_list;

struct proc *curproc() { return curthread->proc ? curthread->proc : &proc0; }

static void set_name(struct proc *p, const char *path) {
    const char *base = path;
    for (const char *c = path; *c; c++) {
        if (*c == '/') {
            base = c + 1;
        }
    }
    int i = 0;
    for (; base[i] && i < PROC_NAME_MAX - 1; i++) {
        p->name[i] = base[i];
    }
    p->name[i] = '\0';
}

static struct proc *proc_alloc(const char *name) {
    struct proc *p = kmalloc(sizeof(*p));
    if (!p) {
        return nullptr;
    }
    memset(p, 0, sizeof(*p));

    set_name(p, name);
    p->start_time = time_get_real() / NSEC;
    waitq_init(&p->child_exit);
    waitq_init(&p->stop_wait);
    waitq_init(&p->exec_wait);
    spin_lock_init(&p->files_lock, "files");

    p->vm = vm_create();
    if (!p->vm) {
        kfree(p);
        return nullptr;
    }
    return p;
}

static void drop_cwd(struct proc *p) {
    if (p->cwd) {
        vnode_put(p->cwd);
        p->cwd = nullptr;
    }
}

static void proc_free(struct proc *p) {
    fd_close_all(p);
    drop_cwd(p);
    vm_destroy(p->vm);
    kfree(p);
}

static struct thread *new_thread(struct proc *p, thread_entry_t entry,
                                 void *arg) {
    struct thread *t = thread_alloc(p->name, entry, arg, SCHED_OTHER, 0);
    if (t) {
        t->proc = p;
        t->pmap = p->vm->pmap;
        t->detached = 1;
        context_fpu_init(t);
        signal_thread_init(t, nullptr);
    }
    return t;
}

static struct thread *proc_thread(struct proc *p, thread_entry_t entry,
                                  void *arg) {
    struct thread *t = new_thread(p, entry, arg);
    if (t) {
        p->threads = t;
        p->nthreads = 1;
    }
    return t;
}

static void proc_start(struct proc *p, struct proc *parent) {
    p->pid = next_pid++;
    p->threads->utid = p->pid;
    p->pgid = parent->pgid;
    p->sid = parent->sid;
    p->ctty = parent->ctty;
    p->cwd = parent->cwd ? vnode_ref(parent->cwd) : nullptr;
    p->umask = parent->umask;
    p->nice = parent->nice;
    if (parent == &proc0) {
        rlimit_init(p);
    } else {
        memcpy(p->rlim, parent->rlim, sizeof(p->rlim));
    }
    if (p->pid == 1) {
        initproc = p;
        p->pgid = p->sid = 1;
        p->ctty = nullptr;
    }
    p->all_next = proc_list;
    proc_list = p;
    p->parent = parent;
    p->sibling = parent->children;
    parent->children = p;
    sched_enqueue(p->threads);
}

struct user_entry {
    uintptr_t rip;
    uintptr_t rsp;
};

static void *user_start(void *arg) {
    struct user_entry e = *(struct user_entry *)arg;
    kfree(arg);
    usermode_enter(e.rip, e.rsp);
}

static void exec_creds(struct cred *c, const struct vnode *file) {
    if (file->mode & S_ISUID) {
        c->euid = file->uid;
    }
    if (file->mode & S_ISGID) {
        c->egid = file->gid;
    }
    c->suid = c->euid;
    c->sgid = c->egid;
}

static int load_program(struct vmspace *vm, const char *path,
                        struct vnode *given, const struct exec_args *a,
                        struct user_entry *e, struct cred *cred) {
    struct vnode *file = given ? vnode_ref(given) : nullptr;
    int err = given ? vfs_exec_check(given) : vfs_exec_open(path, &file);
    if (err) {
        if (given) {
            vnode_put(file);
        }
        return err;
    }
    struct exec_image img;
    struct exec_layout l;
    exec_layout(vm, &l);
    char *interp = kmalloc(EXEC_INTERP_MAX);
    err = interp ? exec_load(vm, file, l.pie_base, &img, interp, 1) : -ENOMEM;
    if (!err) {
        vm->brk_base += l.brk_gap;
        vm->brk = vm->brk_base;
    }
    uintptr_t start = img.entry;
    img.interp_base = 0;
    if (!err && interp[0]) {
        struct vnode *ld;
        struct exec_image li;
        err = vfs_exec_open(interp, &ld);
        if (!err) {
            err = exec_load(vm, ld, l.interp_base, &li, nullptr, 0);
            vnode_put(ld);
        }
        start = li.entry;
        img.interp_base = li.base;
    }
    kfree(interp);
    if (!err) {
        exec_creds(cred, file);
        err = exec_setup_stack(vm, a, &img, cred, path, &e->rsp);
        e->rip = start;
    }
    vnode_put(file);
    return err;
}

static void set_cmdline(struct proc *p, const struct exec_args *a) {
    size_t n = 0;
    for (int i = 0, off = 0; i < a->argc && (size_t)off < a->len; i++) {
        size_t len = 0;
        while ((size_t)off + len < a->len && a->buf[off + len]) {
            len++;
        }
        if (n + len + 1 > PROC_CMD_MAX) {
            break;
        }
        memcpy(p->cmdline + n, a->buf + off, len + 1);
        n += len + 1;
        off += (int)len + 1;
    }
    p->cmdline_len = n;
}

struct proc *proc_spawn(const char *path, const char *const *argv,
                        const char *const *envp) {
    struct proc *p = proc_alloc(path);
    if (!p) {
        return nullptr;
    }

    struct exec_args a;
    struct user_entry *e = kmalloc(sizeof(*e));
    int err = e ? exec_args_from_kernel(&a, argv, envp) : -ENOMEM;
    p->cred = curproc()->cred;
    if (!err) {
        err = load_program(p->vm, path, nullptr, &a, e, &p->cred);
        set_cmdline(p, &a);
        exec_args_free(&a);
    }

    struct file *console = err ? nullptr : vfs_console();
    if (!console || !proc_thread(p, user_start, e)) {
        if (console) {
            file_unref(console);
        }
        kfree(e);
        proc_free(p);
        return nullptr;
    }
    p->fds[0] = console;
    p->fds[1] = file_ref(console);
    p->fds[2] = file_ref(console);

    uint64_t flags = spin_lock_irqsave(&sched_lock);
    proc_start(p, curproc());
    spin_unlock_irqrestore(&sched_lock, flags);
    return p;
}

static int sole_thread(struct proc *p);

int proc_exec(const char *path, struct vnode *given,
              const struct exec_args *a) {
    struct proc *p = curproc();
    if (!p) {
        return -EINVAL;
    }

    struct vmspace *vm = vm_create();
    if (!vm) {
        return -ENOMEM;
    }
    struct user_entry e;
    struct cred cred = p->cred;
    int err = load_program(vm, path, given, a, &e, &cred);
    if (err) {
        vm_destroy(vm);
        return err;
    }
    if (!sole_thread(p)) {
        vm_destroy(vm);
        proc_thread_exit(0);
    }

    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct vmspace *old = p->vm;
    p->vm = vm;
    curthread->pmap = vm->pmap;
    pmap_activate(vm->pmap);
    spin_unlock_irqrestore(&sched_lock, flags);

    vm_destroy(old);
    set_name(p, path);
    set_cmdline(p, a);
    signal_exec(p);
    time_exec(p);
    p->execed = 1;
    fd_close_on_exec(p);
    p->cred = cred;
    context_exec(e.rip, e.rsp);
    return 0;
}

static int sole_thread(struct proc *p) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    int ok = !p->exiting;
    if (ok && p->nthreads > 1) {
        p->exiting = EXIT_EXEC;
        signal_kick_others_locked(p);
        while (p->nthreads > 1) {
            waitq_sleep(&p->exec_wait);
        }
        p->exiting = 0;
    }
    if (ok) {
        curthread->utid = p->pid;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return ok;
}

static void *fork_placeholder(void *arg) { return arg; }

static uint64_t count_procs(uid_t ruid) {
    uint64_t n = 0;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (struct proc *q = proc_list; q; q = q->all_next) {
        n += q->state == PROC_ALIVE && q->cred.ruid == ruid;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return n;
}

pid_t proc_fork() {
    struct proc *parent = curthread->proc;
    if (!parent) {
        return -EINVAL;
    }

    if (parent->cred.ruid != 0 && parent->cred.euid != 0 &&
        count_procs(parent->cred.ruid) >= parent->rlim[RLIMIT_NPROC].cur) {
        return -EAGAIN;
    }
    struct proc *child = proc_alloc(parent->name);
    if (!child) {
        return -ENOMEM;
    }
    if (vm_copy(child->vm, parent->vm) != 0 ||
        !proc_thread(child, fork_placeholder, nullptr)) {
        proc_free(child);
        return -ENOMEM;
    }
    context_setup_fork(child->threads);
    sched_setscheduler(child->threads, curthread->policy,
                       curthread->base_priority);
    child->cred = parent->cred;
    memcpy(child->cmdline, parent->cmdline, parent->cmdline_len);
    child->cmdline_len = parent->cmdline_len;
    signal_fork(child, parent);
    time_fork(child);
    fd_fork(child, parent);

    uint64_t flags = spin_lock_irqsave(&sched_lock);
    proc_start(child, parent);
    pid_t pid = child->pid;
    spin_unlock_irqrestore(&sched_lock, flags);
    return pid;
}

long proc_clone_thread(unsigned long flags, uintptr_t sp, int *uptid,
                       int *uctid, uintptr_t tls) {
    struct proc *p = curproc();
    struct thread *t = new_thread(p, fork_placeholder, nullptr);
    if (!t) {
        return -EAGAIN;
    }
    context_setup_clone(t, sp, tls, (flags & CLONE_SETTLS) != 0);
    sched_setscheduler(t, curthread->policy, curthread->base_priority);
    signal_thread_init(t, curthread);
    if (flags & CLONE_CHILD_CLEARTID) {
        t->clear_tid = (uintptr_t)uctid;
    }

    uint64_t lf = spin_lock_irqsave(&sched_lock);
    if (p->exiting) {
        spin_unlock_irqrestore(&sched_lock, lf);
        thread_free(t);
        return -EAGAIN;
    }
    int tid = next_pid++;
    t->utid = tid;
    t->proc_next = p->threads;
    p->threads = t;
    p->nthreads++;
    spin_unlock_irqrestore(&sched_lock, lf);

    if (((flags & CLONE_PARENT_SETTID) &&
         copy_to_user(uptid, &tid, sizeof(tid)) != 0) ||
        ((flags & CLONE_CHILD_SETTID) &&
         copy_to_user(uctid, &tid, sizeof(tid)) != 0)) {
        return -EFAULT;
    }
    lf = spin_lock_irqsave(&sched_lock);
    sched_enqueue(t);
    spin_unlock_irqrestore(&sched_lock, lf);
    return tid;
}

struct thread *proc_find_thread_locked(pid_t tid) {
    for (struct proc *p = proc_list; p; p = p->all_next) {
        for (struct thread *t = p->threads; t; t = t->proc_next) {
            if (t->utid == tid) {
                return t;
            }
        }
    }
    return nullptr;
}

static int pgrp_has_stopped(pid_t pgid);

#define ORPHAN_CHECKS 64

// Whether an exit may orphan g: someone is stopped in it, and it is not
// orphaned yet.
static int may_orphan(pid_t g) {
    return g && pgrp_has_stopped(g) && !pgrp_orphaned_locked(g);
}

static void child_info(struct proc *c, struct siginfo *info) {
    int killed = (c->status & 0x7f) != 0;
    *info = (struct siginfo){.si_signo = SIGCHLD,
                             .si_code = killed ? CLD_KILLED : CLD_EXITED,
                             .pid = c->pid,
                             .uid = c->cred.ruid,
                             .status = killed ? c->status & 0x7f
                                              : (c->status >> 8) & 0xff};
}

void proc_exit(int status) {
    struct proc *p = curthread->proc;
    if (!p) {
        thread_exit(nullptr);
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    if (!p->exiting || p->exiting == EXIT_EXEC) {
        p->exiting = EXIT_GROUP;
        p->exit_status = status;
        signal_kick_others_locked(p);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    proc_thread_exit(status);
}

static void clear_child_tid(struct thread *t) {
    int zero = 0;
    if (t->clear_tid &&
        copy_to_user((void *)t->clear_tid, &zero, sizeof(zero)) == 0) {
        futex_wake(t->proc->vm, t->clear_tid, 1);
    }
    t->clear_tid = 0;
}

[[noreturn]] static void teardown(struct proc *p, int status);

void proc_thread_exit(int status) {
    struct thread *t = curthread;
    struct proc *p = t->proc;
    fd_return_borrowed();
    futex_exit_robust(t);
    clear_child_tid(t);
    signal_thread_exit(t);

    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (struct thread **tp = &p->threads; *tp; tp = &(*tp)->proc_next) {
        if (*tp == t) {
            *tp = t->proc_next;
            break;
        }
    }
    p->cpu_ns += time_thread_cpu(t);
    if (--p->nthreads > 0) {
        if (p->exiting == EXIT_EXEC && p->nthreads == 1) {
            waitq_wakeup_all(&p->exec_wait);
        }
        thread_exit_locked(nullptr);
    }
    if (p->exiting == EXIT_GROUP) {
        status = p->exit_status;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    teardown(p, status);
}

[[noreturn]] static void teardown(struct proc *p, int status) {
    fd_close_all(p);
    drop_cwd(p);
    vm_clear(p->vm);
    ipc_exit(p);
    signal_exit(p);
    time_exit(p);

    spin_lock_irqsave(&sched_lock);

    pid_t groups[ORPHAN_CHECKS];
    int ngroups = 0;
    if (may_orphan(p->pgid)) {
        groups[ngroups++] = p->pgid;
    }
    for (struct proc *c = p->children; c && ngroups < ORPHAN_CHECKS;
         c = c->sibling) {
        if (may_orphan(c->pgid)) {
            groups[ngroups++] = c->pgid;
        }
    }
    if (p->pid == p->sid) {
        tty_session_ended_locked(p);
    }

    struct proc *heir = (initproc && initproc != p) ? initproc : &proc0;
    while (p->children) {
        struct proc *c = p->children;
        p->children = c->sibling;
        c->parent = heir;
        c->sibling = heir->children;
        heir->children = c;
        if (c->state == PROC_ZOMBIE) {
            waitq_wakeup_all(&heir->child_exit);
        }
    }

    p->state = PROC_ZOMBIE;
    p->status = status;

    for (int i = 0; i < ngroups; i++) {
        pid_t g = groups[i];
        if (pgrp_orphaned_locked(g) && pgrp_has_stopped(g)) {
            signal_group_locked(g, SIGHUP);
            signal_group_locked(g, SIGCONT);
        }
    }

    struct proc *parent = p->parent;
    const struct k_sigaction *act = &parent->sig_actions[SIGCHLD];
    struct siginfo info;
    child_info(p, &info);
    if (act->handler != SIG_IGN) {
        signal_send_info_locked(parent, &info);
    }
    if ((act->handler == SIG_IGN || (act->flags & SA_NOCLDWAIT)) &&
        parent != heir && heir != &proc0) {
        for (struct proc **pp = &parent->children; *pp; pp = &(*pp)->sibling) {
            if (*pp == p) {
                *pp = p->sibling;
                break;
            }
        }
        p->parent = heir;
        p->sibling = heir->children;
        heir->children = p;
        waitq_wakeup_all(&heir->child_exit);
    }
    waitq_wakeup_all(&parent->child_exit);

    thread_exit_locked(nullptr);
}

static int wanted(struct proc *self, struct proc *c, pid_t pid) {
    return pid > 0     ? c->pid == pid
           : pid == -1 ? 1
           : pid == 0  ? c->pgid == self->pgid
                       : c->pgid == -pid;
}

pid_t proc_wait(pid_t pid, int *status, int options, struct siginfo *info,
                void *rusage) {
    struct proc *self = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    int intr = 0;

    while (1) {
        int found = 0;
        for (struct proc **pp = &self->children; *pp; pp = &(*pp)->sibling) {
            struct proc *c = *pp;
            if (!wanted(self, c, pid)) {
                continue;
            }
            found = 1;
            if (c->state == PROC_ALIVE) {
                int stop =
                    (options & WUNTRACED) && c->stopped && c->stop_report;
                int cont = (options & WCONTINUED) && c->cont_report;
                if (!stop && !cont) {
                    continue;
                }
                if (status) {
                    *status = stop ? (c->stop_sig << 8) | 0x7f : 0xffff;
                }
                if (info) {
                    *info = (struct siginfo){
                        .si_signo = SIGCHLD,
                        .si_code = stop ? CLD_STOPPED : CLD_CONTINUED,
                        .pid = c->pid,
                        .uid = c->cred.ruid,
                        .status = stop ? c->stop_sig : SIGCONT};
                }
                if (!(options & WNOWAIT)) {
                    c->stop_report = c->cont_report = 0;
                }
                pid_t cpid = c->pid;
                spin_unlock_irqrestore(&sched_lock, flags);
                return cpid;
            }
            if (!(options & WEXITED)) {
                continue;
            }
            pid_t cpid = c->pid;
            if (status) {
                *status = c->status;
            }
            if (info) {
                child_info(c, info);
            }
            if (rusage) {
                time_rusage(c, 2, rusage);
            }
            if (options & WNOWAIT) {
                spin_unlock_irqrestore(&sched_lock, flags);
                return cpid;
            }

            *pp = c->sibling;
            time_reap(self, c);
            for (struct proc **lp = &proc_list; *lp; lp = &(*lp)->all_next) {
                if (*lp == c) {
                    *lp = c->all_next;
                    break;
                }
            }
            spin_unlock_irqrestore(&sched_lock, flags);
            proc_free(c);
            return cpid;
        }

        if (!found || (options & WNOHANG) || intr) {
            spin_unlock_irqrestore(&sched_lock, flags);
            return !found ? -ECHILD : intr ? -ERESTARTSYS : 0;
        }
        intr = waitq_sleep_intr(&self->child_exit) != 0;
    }
}

struct proc *proc_find_locked(pid_t pid) {
    for (struct proc *p = proc_list; p; p = p->all_next) {
        if (p->pid == pid) {
            return p;
        }
    }
    return nullptr;
}

static int group_in_session(pid_t pgid, pid_t sid) {
    for (struct proc *q = proc_list; q; q = q->all_next) {
        if (q->pgid == pgid && q->sid == sid && q->state == PROC_ALIVE) {
            return 1;
        }
    }
    return 0;
}

int proc_setpgid(pid_t pid, pid_t pgid) {
    struct proc *self = curproc();
    if (pgid < 0) {
        return -EINVAL;
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *p = pid ? proc_find_locked(pid) : self;
    int err = 0;
    if (!p || p->state != PROC_ALIVE || (p != self && p->parent != self)) {
        err = -ESRCH;
    } else if (p->sid != self->sid || p->pid == p->sid) {
        return -EPERM;
    } else {
        pid_t g = pgid ? pgid : p->pid;
        if (g != p->pid && !group_in_session(g, p->sid)) {
            err = -EPERM;
        } else {
            p->pgid = g;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return err;
}

pid_t proc_setsid() {
    struct proc *self = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    pid_t ret = self->pid;
    for (struct proc *q = proc_list; q; q = q->all_next) {
        if (q->pgid == self->pid && q->state == PROC_ALIVE) {
            ret = -EPERM;
            break;
        }
    }
    if (ret > 0) {
        self->sid = self->pgid = self->pid;
        self->ctty = nullptr;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return ret;
}

pid_t proc_getsid(pid_t pid) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *p = pid ? proc_find_locked(pid) : curproc();
    pid_t sid = p ? p->sid : -ESRCH;
    spin_unlock_irqrestore(&sched_lock, flags);
    return sid;
}

int pgrp_orphaned_locked(pid_t pgid) {
    for (struct proc *q = proc_list; q; q = q->all_next) {
        if (q->pgid != pgid || q->state != PROC_ALIVE) {
            continue;
        }
        struct proc *up = q->parent;
        if (up && up->state == PROC_ALIVE && up->pgid != pgid &&
            up->sid == q->sid) {
            return 0;
        }
    }
    return 1;
}

static int pgrp_has_stopped(pid_t pgid) {
    for (struct proc *q = proc_list; q; q = q->all_next) {
        if (q->pgid == pgid && q->state == PROC_ALIVE && q->stopped) {
            return 1;
        }
    }
    return 0;
}

pid_t proc_getpgid(pid_t pid) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *p = pid ? proc_find_locked(pid) : curproc();
    pid_t pgid = p ? p->pgid : -ESRCH;
    spin_unlock_irqrestore(&sched_lock, flags);
    return pgid;
}

/*
 * resource limits
 */

#define MIB (1ULL << 24)

void rlimit_init(struct proc *p) {
    for (int i = 0; i < RLIM_NLIMITS; i++) {
        p->rlim[i] = (struct rlimit64){RLIM_INFINITY, RLIM_INFINITY};
    }
    p->rlim[RLIMIT_STACK] = (struct rlimit64){8 * MIB, RLIM_INFINITY};
    p->rlim[RLIMIT_CORE] = (struct rlimit64){0, RLIM_INFINITY};
    p->rlim[RLIMIT_NPROC] = (struct rlimit64){4096, 4096};
    p->rlim[RLIMIT_NOFILE] = (struct rlimit64){PROC_FD_MAX, PROC_FD_MAX};
    p->rlim[RLIMIT_MEMLOCK] = (struct rlimit64){8 * MIB, 8 * MIB};
    p->rlim[13] = (struct rlimit64){0, 0}; // RLIMIT_NICE
    p->rlim[14] = (struct rlimit64){0, 0}; // RLIMIT_RTPRIO
}

uint64_t rlimit_cur(int which) { return curproc()->rlim[which].cur; }

static int may_limit(struct proc *self, struct proc *q) {
    struct cred *a = &self->cred;
    struct cred *b = &q->cred;
    return a->euid == 0 ||
           (a->ruid == b->ruid && a->ruid == b->euid && a->ruid == b->suid &&
            a->rgid == b->rgid && a->rgid == b->egid && a->rgid == b->sgid);
}

long sys_prlimit64(long pid, long which, const struct rlimit64 *unew,
                   struct rlimit64 *uold) {
    if (which < 0 || which >= RLIM_NLIMITS) {
        return -EINVAL;
    }
    struct rlimit64 nl;
    if (unew && copy_from_user(&nl, unew, sizeof(nl)) != 0) {
        return -EFAULT;
    }
    if (unew && nl.cur > nl.max) {
        return -EINVAL;
    }
    struct proc *self = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *q = pid ? proc_find_locked((pid_t)pid) : self;
    long err = 0;
    if (!q) {
        err = -ESRCH;
    } else if (q != self && !may_limit(self, q)) {
        err = -EPERM;
    }
    struct rlimit64 old = q ? q->rlim[which] : (struct rlimit64){0};
    if (!err && unew) {
        if (nl.max > old.max && self->cred.euid != 0) {
            err = -EPERM;
        } else if (which == RLIMIT_NOFILE && nl.max > PROC_FD_MAX) {
            err = -EPERM;
        } else {
            q->rlim[which] = nl;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    if (!err && uold && copy_to_user(uold, &old, sizeof(old)) != 0) {
        err = -EFAULT;
    }
    return err;
}
