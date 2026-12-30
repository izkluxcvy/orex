#include <stddef.h>
#include <stdint.h>

#include <errno.h>
#include <exec.h>
#include <fd.h>
#include <futex.h>
#include <ipc.h>
#include <kmalloc.h>
#include <kstring.h>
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

// root, as are its threads
struct proc proc0 = {.name = "kernel", .umask = 022};
static pid_t next_pid = 1;
static struct proc *init_proc; // pid 1, which adopts orphans
struct proc *proc_list;

struct proc *curproc() { return curthread->proc ? curthread->proc : &proc0; }

static void set_name(struct proc *proc, const char *path) {
    const char *base = path;
    for (const char *pos = path; *pos; pos++) {
        if (*pos == '/') {
            base = pos + 1;
        }
    }
    int i = 0;
    for (; base[i] && i < PROC_NAME_MAX - 1; i++) {
        proc->name[i] = base[i];
    }
    proc->name[i] = '\0';
}

static struct proc *alloc_proc(const char *name) {
    // Allocate zeroed memory
    struct proc *proc = kmalloc(sizeof(*proc));
    if (!proc) {
        return nullptr;
    }
    memset(proc, 0, sizeof(*proc));

    // Set its name, and the queues
    set_name(proc, name);
    proc->start_time = time_get_real() / NSEC;
    waitq_init(&proc->child_exit);
    waitq_init(&proc->stop_wait);
    waitq_init(&proc->exec_wait);
    spin_lock_init(&proc->files_lock, "files");

    // Make an address space
    proc->vm = vm_create();
    if (!proc->vm) {
        kfree(proc);
        return nullptr;
    }
    return proc;
}

static void drop_cwd(struct proc *proc) {
    if (proc->cwd) {
        vnode_put(proc->cwd);
        proc->cwd = nullptr;
    }
}

static void free_proc(struct proc *proc) {
    fd_close_all(proc);
    drop_cwd(proc);
    vm_destroy(proc->vm);
    kfree(proc);
}

static struct thread *make_thread(struct proc *proc, thread_entry_t entry,
                                  void *arg) {
    struct thread *thread =
        thread_alloc(proc->name, entry, arg, SCHED_OTHER, 0);
    if (thread) {
        thread->proc = proc;
        thread->pmap = proc->vm->pmap;
        // freed as it exits; the process is what is waited for
        thread->detached = true;
        context_fpu_init(thread);
        signal_thread_init(thread, nullptr);
    }
    return thread;
}

// A process's first thread.
static struct thread *make_first_thread(struct proc *proc, thread_entry_t entry,
                                        void *arg) {
    struct thread *thread = make_thread(proc, entry, arg);
    if (thread) {
        proc->threads = thread;
        proc->thread_count = 1;
    }
    return thread;
}

// Both with sched_lock held.
static void add_child(struct proc *parent, struct proc *child) {
    child->parent = parent;
    child->sibling = parent->children;
    parent->children = child;
}

static void remove_child(struct proc *parent, struct proc *child) {
    struct proc **link = &parent->children;
    while (*link != child) {
        link = &(*link)->sibling;
    }
    *link = child->sibling;
}

// A number of its own, a place among its parent's children, and it may run;
// sched_lock held.
static void start_proc(struct proc *proc, struct proc *parent) {
    // Give it a pid; copy its group, session and the like from the parent
    proc->pid = next_pid++;
    proc->threads->user_tid = proc->pid;
    proc->pgid = parent->pgid;
    proc->sid = parent->sid;
    proc->ctty = parent->ctty;
    proc->cwd = parent->cwd ? vnode_ref(parent->cwd) : nullptr;
    proc->umask = parent->umask;
    proc->nice = parent->nice;
    memcpy(proc->limits, parent->limits, sizeof(proc->limits));

    // pid 1 is init
    if (proc->pid == 1) { // leads its own session, with no terminal yet
        init_proc = proc;
        proc->pgid = proc->sid = 1;
        proc->ctty = nullptr;
    }

    // Put it on the lists; let it run
    proc->all_next = proc_list;
    proc_list = proc;
    add_child(parent, proc);
    sched_enqueue(proc->threads);
}

struct user_entry {
    uintptr_t rip;
    uintptr_t rsp;
};

static void *enter_user_mode(void *arg) {
    struct user_entry entry = *(struct user_entry *)arg;
    kfree(arg);
    usermode_enter(entry.rip, entry.rsp);
}

static void apply_setid_bits(struct cred *cred, const struct vnode *file) {
    if (file->mode & S_ISUID) {
        cred->euid = file->uid;
    }
    if (file->mode & S_ISGID) {
        cred->egid = file->gid;
    }
    cred->suid = cred->euid;
    cred->sgid = cred->egid;
}

// *cred goes in as the caller's and comes out as the program's. given,
// if not null, is the file already looked up (fexecve's).
static int load_program(struct vmspace *vm, const char *path,
                        struct vnode *given, const struct exec_args *args,
                        struct user_entry *entry, struct cred *cred) {
    // Open the file, or take the one given
    struct vnode *file = given ? vnode_ref(given) : nullptr;
    int err = given ? vfs_check_program(given) : vfs_open_program(path, &file);
    if (err) {
        if (given) {
            vnode_put(file);
        }
        return err;
    }

    // Map the program
    struct exec_image image = {0};
    struct exec_layout layout;
    exec_choose_layout(vm, &layout);
    char *interp = kmalloc(EXEC_INTERP_MAX);
    err = interp ? exec_load(vm, file, layout.pie_base, &image, interp, true)
                 : -ENOMEM;
    if (!err) {
        vm->brk_base += layout.brk_gap;
        vm->brk = vm->brk_base;
    }

    // A dynamic program: map its linker too, which starts first
    uintptr_t start = image.entry;
    if (!err && interp[0]) {
        struct vnode *linker;
        struct exec_image linker_image = {0};
        err = vfs_open_program(interp, &linker);
        if (!err) {
            err = exec_load(vm, linker, layout.interp_base, &linker_image,
                            nullptr, false);
            vnode_put(linker);
        }
        start = linker_image.entry;
        image.interp_base = linker_image.base;
    }
    kfree(interp);

    // Set up its stack
    if (!err) {
        apply_setid_bits(cred, file);
        err = exec_setup_stack(vm, args, &image, cred, path, &entry->rsp);
        entry->rip = start;
    }
    vnode_put(file); // the mappings hold their own references
    return err;
}

// argv's strings, as many as fit, for /proc/<pid>/cmdline.
static void set_cmdline(struct proc *proc, const struct exec_args *args) {
    const char *arg = args->buf;
    size_t len = 0;
    for (int i = 0; i < args->argc; i++) {
        size_t arg_size = strlen(arg) + 1;
        if (len + arg_size > PROC_CMD_MAX) {
            break;
        }
        memcpy(proc->cmdline + len, arg, arg_size);
        len += arg_size;
        arg += arg_size;
    }
    proc->cmdline_len = len;
}

struct proc *proc_spawn(const char *path, const char *const *argv,
                        const char *const *envp) {
    struct proc *proc = alloc_proc(path);
    if (!proc) {
        return nullptr;
    }

    struct exec_args args;
    struct user_entry *entry = kmalloc(sizeof(*entry));
    int err = entry ? exec_copy_kernel_args(&args, argv, envp) : -ENOMEM;
    proc->cred = curproc()->cred;
    rlimit_init(curproc()); // init's stack is as long as our limit says
    if (!err) {
        err = load_program(proc->vm, path, nullptr, &args, entry, &proc->cred);
        set_cmdline(proc, &args);
        exec_free_args(&args);
    }

    struct file *console = err ? nullptr : vfs_open_console();
    if (!console || !make_first_thread(proc, enter_user_mode, entry)) {
        if (console) {
            file_unref(console);
        }
        kfree(entry);
        free_proc(proc);
        return nullptr;
    }
    proc->fds[0] = console;
    proc->fds[1] = file_ref(console);
    proc->fds[2] = file_ref(console);

    uint64_t flags = spin_lock_irqsave(&sched_lock);
    start_proc(proc, curproc());
    spin_unlock_irqrestore(&sched_lock, flags);
    return proc;
}

static bool end_other_threads(struct proc *proc);

// The caller's program gives way to another: same process, new memory.
int proc_exec(const char *path, struct vnode *given,
              const struct exec_args *args) {
    struct proc *proc = curthread->proc;
    if (!proc) {
        return -EINVAL;
    }

    // Load the program into a new address space
    struct vmspace *vm = vm_create();
    if (!vm) {
        return -ENOMEM;
    }
    struct user_entry entry;
    struct cred cred = proc->cred;
    int err = load_program(vm, path, given, args, &entry, &cred);
    if (err) {
        vm_destroy(vm); // the caller's image is untouched on failure
        return err;
    }

    // Hand on its robust mutexes; the new program registers its own
    futex_exit_robust(curthread);
    curthread->robust_list = 0;
    curthread->clear_tid = 0;

    // Make the other threads go first
    if (!end_other_threads(proc)) {
        vm_destroy(vm);
        proc_thread_exit(0); // exit_group got there first
    }

    // Switch to the new one
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct vmspace *old = proc->vm;
    proc->vm = vm;
    curthread->pmap = vm->pmap;
    pmap_activate(vm->pmap);
    spin_unlock_irqrestore(&sched_lock, flags);

    // Free the old one; reset the rest
    vm_destroy(old);
    set_name(proc, path);
    set_cmdline(proc, args);
    signal_exec(proc);
    time_drop_timers(proc);
    proc->execed = true;
    fd_close_on_exec(proc);
    proc->cred = cred;
    context_start_program(entry.rip, entry.rsp);
    return 0;
}

// Past the point of no return, exec ends the other threads; this one
// carries on as the process, with its pid as tid. 0 if exit_group won.
static bool end_other_threads(struct proc *proc) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    bool is_alone = !proc->exiting;
    if (is_alone && proc->thread_count > 1) {
        proc->exiting = EXIT_EXEC;
        signal_kick_others_locked(proc);
        while (proc->thread_count > 1) {
            waitq_sleep(&proc->exec_wait);
        }
        is_alone = proc->exiting == EXIT_EXEC; // or exit_group came meanwhile
        if (is_alone) {
            proc->exiting = 0;
        }
    }
    if (is_alone) {
        curthread->user_tid = proc->pid;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return is_alone;
}

static void *fork_placeholder(void *arg) { return arg; } // never runs

static uint64_t count_procs(uid_t ruid) {
    uint64_t count = 0;
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        count += proc->state == PROC_ALIVE && proc->cred.ruid == ruid;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return count;
}

// The caller's process, twice: the child's memory a copy, its thread about to
// return 0.
pid_t proc_fork() {
    struct proc *parent = curthread->proc;
    if (!parent) {
        return -EINVAL;
    }

    // Too many processes?
    if (parent->cred.ruid != 0 && parent->cred.euid != 0 &&
        count_procs(parent->cred.ruid) >= parent->limits[RLIMIT_NPROC].cur) {
        return -EAGAIN;
    }

    // Copy the memory; make a thread
    struct proc *child = alloc_proc(parent->name);
    if (!child) {
        return -ENOMEM;
    }
    if (vm_copy(child->vm, parent->vm) != 0 ||
        !make_first_thread(child, fork_placeholder, nullptr)) {
        free_proc(child);
        return -ENOMEM;
    }

    // Make it return 0; copy the rest
    context_setup_fork(child->threads); // returns to user with rax = 0
    sched_setscheduler(child->threads, curthread->policy,
                       curthread->base_priority);
    child->cred = parent->cred;
    memcpy(child->cmdline, parent->cmdline, parent->cmdline_len);
    child->cmdline_len = parent->cmdline_len;
    signal_fork(child, parent);
    time_init_child(child);
    fd_fork(child, parent);

    // Start it
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    start_proc(child, parent);
    pid_t pid = child->pid;
    spin_unlock_irqrestore(&sched_lock, flags);
    return pid;
}

// A thread in the caller's process, returning 0 on sp, as clone makes it.
long proc_clone_thread(unsigned long flags, uintptr_t sp, int *user_parent_tid,
                       int *user_child_tid, uintptr_t tls) {
    struct proc *proc = curproc();
    struct thread *thread = make_thread(proc, fork_placeholder, nullptr);
    if (!thread) {
        return -EAGAIN;
    }

    // Set it up from the caller
    context_setup_clone(thread, sp, tls, (flags & CLONE_SETTLS) != 0);
    sched_setscheduler(thread, curthread->policy, curthread->base_priority);
    signal_thread_init(thread, curthread);
    if (flags & CLONE_CHILD_CLEARTID) {
        thread->clear_tid = (uintptr_t)user_child_tid;
    }

    // Give it a tid; join the process
    uint64_t lock_flags = spin_lock_irqsave(&sched_lock);
    if (proc->exiting) {
        spin_unlock_irqrestore(&sched_lock, lock_flags);
        thread_free(thread);
        return -EAGAIN;
    }
    int tid = next_pid++;
    thread->user_tid = tid;
    thread->proc_next = proc->threads;
    proc->threads = thread;
    proc->thread_count++;
    spin_unlock_irqrestore(&sched_lock, lock_flags);

    // Write the tid out before it runs, so either side can count on it
    if (((flags & CLONE_PARENT_SETTID) &&
         copy_to_user(user_parent_tid, &tid, sizeof(tid)) != 0) ||
        ((flags & CLONE_CHILD_SETTID) &&
         copy_to_user(user_child_tid, &tid, sizeof(tid)) != 0)) {
        tid = -EFAULT; // it still runs, as on Linux
    }

    // Let it run
    lock_flags = spin_lock_irqsave(&sched_lock);
    sched_enqueue(thread);
    spin_unlock_irqrestore(&sched_lock, lock_flags);
    return tid;
}

struct thread *proc_find_thread_locked(pid_t tid) {
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        for (struct thread *thread = proc->threads; thread;
             thread = thread->proc_next) {
            if (thread->user_tid == tid) {
                return thread;
            }
        }
    }
    return nullptr;
}

static bool has_stopped_member(pid_t pgid);

#define ORPHAN_CHECKS 64 // groups looked at when a process exits

// Someone is stopped in it, and it is not orphaned yet: an exit may change
// that.
static bool can_orphan(pid_t pgid) {
    return pgid && has_stopped_member(pgid) && !is_pgrp_orphaned_locked(pgid);
}

// The groups proc's exit may orphan, its own and its children's; how many.
static int find_groups_at_risk(const struct proc *proc, pid_t *pgids) {
    int count = 0;
    if (can_orphan(proc->pgid)) {
        pgids[count++] = proc->pgid;
    }
    for (struct proc *child = proc->children; child; child = child->sibling) {
        if (count < ORPHAN_CHECKS && can_orphan(child->pgid)) {
            pgids[count++] = child->pgid;
        }
    }
    return count;
}

// POSIX: a newly orphaned group with stopped members gets HUP and CONT.
static void signal_orphaned_groups(const pid_t *pgids, int count) {
    for (int i = 0; i < count; i++) {
        if (is_pgrp_orphaned_locked(pgids[i]) && has_stopped_member(pgids[i])) {
            signal_send_group_locked(pgids[i], SIGHUP);
            signal_send_group_locked(pgids[i], SIGCONT);
        }
    }
}

static void fill_exit_info(struct proc *child, struct siginfo *info) {
    int signal = W_GET_SIGNAL(child->status);
    *info = (struct siginfo){.si_signo = SIGCHLD,
                             .si_code = signal ? CLD_KILLED : CLD_EXITED,
                             .pid = child->pid,
                             .uid = child->cred.ruid,
                             .status = signal ? signal
                                              : W_GET_EXITCODE(child->status)};
}

// Every thread goes; the last one out ends the process with status.
void proc_exit(int status) {
    struct proc *proc = curthread->proc;
    if (!proc) {
        thread_exit(nullptr);
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    if (!proc->exiting || proc->exiting == EXIT_EXEC) {
        proc->exiting = EXIT_GROUP;
        proc->exit_status = status;
        signal_kick_others_locked(proc);
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    proc_thread_exit(status);
}

// set_tid_address's word: zeroed, and pthread_join woken on it.
static void clear_child_tid(struct thread *thread) {
    int zero = 0;
    if (thread->clear_tid &&
        copy_to_user((void *)thread->clear_tid, &zero, sizeof(zero)) == 0) {
        futex_wake(thread->proc->vm, thread->clear_tid, 1);
    }
    thread->clear_tid = 0;
}

[[noreturn]] static void tear_down_proc(struct proc *proc, int status);

// This thread goes; if it was the last, so does the process.
void proc_thread_exit(int status) {
    struct thread *thread = curthread;
    struct proc *proc = thread->proc;
    // Let go of what the thread held
    fd_return_borrowed();
    futex_exit_robust(thread);
    clear_child_tid(thread);
    signal_thread_exit(thread);

    // Take it off the process's list of threads
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    for (struct thread **link = &proc->threads; *link;
         link = &(*link)->proc_next) {
        if (*link == thread) {
            *link = thread->proc_next;
            break;
        }
    }
    proc->cpu_ns += time_get_thread_cpu(thread);

    // Not the last: only the thread goes
    if (--proc->thread_count > 0) {
        if (proc->exiting && proc->thread_count == 1) { // one may be in exec
            waitq_wakeup_all(&proc->exec_wait);
        }
        thread_exit_locked(nullptr); // the others carry on without it
    }

    // Use the status exit_group gave
    if (proc->exiting == EXIT_GROUP) {
        status = proc->exit_status;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    tear_down_proc(proc, status);
}

// SIGCHLD to the parent, and wake it if it waits: proc, a child of its, has
// ended.
static void announce_exit(struct proc *proc) {
    struct proc *parent = proc->parent;
    struct siginfo info;
    fill_exit_info(proc, &info);
    if (parent->sig_actions[SIGCHLD].handler != SIG_IGN) {
        signal_send_info_locked(parent, &info);
    }
    waitq_wakeup_all(&parent->child_exit);
}

static void give_children(struct proc *proc, struct proc *heir) {
    while (proc->children) {
        struct proc *child = proc->children;
        remove_child(proc, child);
        add_child(heir, child);
        if (child->state == PROC_ZOMBIE) {
            announce_exit(child);
        }
    }
}

// Tell the parent. If it does not want zombies, heir gets this one, and reaps
// it.
static void tell_parent(struct proc *proc, struct proc *heir) {
    announce_exit(proc);
    struct proc *parent = proc->parent;
    const struct k_sigaction *action = &parent->sig_actions[SIGCHLD];
    bool is_unwanted =
        action->handler == SIG_IGN || (action->flags & SA_NOCLDWAIT);
    if (is_unwanted && parent != heir && heir != &proc0) {
        remove_child(parent, proc);
        add_child(heir, proc);
        announce_exit(proc);
    }
}

[[noreturn]] static void tear_down_proc(struct proc *proc, int status) {
    // Close the files; free the memory
    fd_close_all(proc);
    drop_cwd(proc);
    vm_clear(proc->vm); // drops the file references too
    ipc_exit(proc);     // SEM_UNDO's adjustments; segments no one has now
    signal_exit(proc);
    time_drop_all_timers(proc);

    // Take the lock and keep it to the end
    spin_lock_irqsave(&sched_lock); // handed to the next thread

    // Note the groups this may orphan, while the family is as it was
    pid_t pgids[ORPHAN_CHECKS];
    int pgid_count = find_groups_at_risk(proc, pgids);
    if (proc->pid == proc->sid) {
        tty_end_session_locked(proc);
    }

    // Give the children to init; become a zombie
    struct proc *heir = (init_proc && init_proc != proc) ? init_proc : &proc0;
    give_children(proc, heir);
    proc->state = PROC_ZOMBIE;
    proc->status = status;

    // Tell the orphaned groups, and the parent
    signal_orphaned_groups(pgids, pgid_count);
    tell_parent(proc, heir);

    thread_exit_locked(nullptr);
}

static bool is_wanted(struct proc *self, struct proc *child, pid_t pid) {
    if (pid > 0) {
        return child->pid == pid;
    }
    if (pid == -1) {
        return true; // any child
    }
    return child->pgid == (pid == 0 ? self->pgid : -pid);
}

// What a living child has to tell: that it stopped, or went on. False if
// nothing new.
static bool take_stop_news(struct proc *child, int options, int *status,
                           struct siginfo *info) {
    bool stopped =
        (options & WUNTRACED) && child->stopped && child->stop_unreported;
    bool continued = (options & WCONTINUED) && child->continue_unreported;
    if (!stopped && !continued) {
        return false;
    }
    if (status) {
        *status = stopped ? W_STOPPED(child->stop_signal) : W_CONTINUED;
    }
    if (info) {
        *info =
            (struct siginfo){.si_signo = SIGCHLD,
                             .si_code = stopped ? CLD_STOPPED : CLD_CONTINUED,
                             .pid = child->pid,
                             .uid = child->cred.ruid,
                             .status = stopped ? child->stop_signal : SIGCONT};
    }
    if (!(options & WNOWAIT)) {
        child->stop_unreported = child->continue_unreported = false;
    }
    return true;
}

// Off every list: only the caller has it now, to free. sched_lock held.
static void forget_child(struct proc *self, struct proc *child) {
    time_add_child_times(self, child);
    remove_child(self, child);
    struct proc **link = &proc_list;
    while (*link != child) {
        link = &(*link)->all_next;
    }
    *link = child->all_next;
}

// pid as waitpid takes it; with WNOWAIT the zombie stays for later.
// rusage, if given, gets the child's times.
pid_t proc_wait(pid_t pid, int *status, int options, struct siginfo *info,
                void *rusage) {
    struct proc *self = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    bool interrupted = false;

    while (1) {
        // Look for a child that has ended, stopped or gone on
        bool found = false;
        for (struct proc *child = self->children; child;
             child = child->sibling) {
            if (!is_wanted(self, child, pid)) {
                continue;
            }
            found = true;
            pid_t child_pid = child->pid;
            if (child->state == PROC_ALIVE &&
                take_stop_news(child, options, status, info)) {
                spin_unlock_irqrestore(&sched_lock, flags);
                return child_pid;
            }
            if (child->state != PROC_ZOMBIE || !(options & WEXITED)) {
                continue;
            }

            // Take its status
            if (status) {
                *status = child->status;
            }
            if (info) {
                fill_exit_info(child, info);
            }
            if (rusage) {
                time_fill_rusage(child, rusage);
            }

            // Free it, unless it is to stay
            bool keep = options & WNOWAIT;
            if (!keep) {
                forget_child(self, child);
            }
            spin_unlock_irqrestore(&sched_lock, flags);
            if (!keep) {
                free_proc(child);
            }
            return child_pid;
        }

        // None yet: return, or sleep until a child changes
        if (!found || (options & WNOHANG) || interrupted) {
            spin_unlock_irqrestore(&sched_lock, flags);
            return !found ? -ECHILD : interrupted ? -ERESTARTSYS : 0;
        }
        interrupted = waitq_sleep_intr(&self->child_exit) != 0;
    }
}

struct proc *proc_find_locked(pid_t pid) {
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->pid == pid) {
            return proc;
        }
    }
    return nullptr;
}

static bool is_group_in_session(pid_t pgid, pid_t sid) {
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->pgid == pgid && proc->sid == sid &&
            proc->state == PROC_ALIVE) {
            return true;
        }
    }
    return false;
}

// POSIX's rules: ourselves or a child not yet past exec, within our
// session, never a session leader, into a group of the same session.
int proc_setpgid(pid_t pid, pid_t pgid) {
    struct proc *self = curproc();
    if (pgid < 0) {
        return -EINVAL;
    }
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *proc = pid ? proc_find_locked(pid) : self;
    int err = 0;
    if (!proc || proc->state != PROC_ALIVE ||
        (proc != self && proc->parent != self)) {
        err = -ESRCH;
    } else if (proc != self && proc->execed) {
        err = -EACCES;
    } else if (proc->sid != self->sid || proc->pid == proc->sid) {
        err = -EPERM;
    } else {
        pid_t group = pgid ? pgid : proc->pid;
        if (group != proc->pid && !is_group_in_session(group, self->sid)) {
            err = -EPERM;
        } else {
            proc->pgid = group;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return err;
}

pid_t proc_setsid() {
    struct proc *self = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    pid_t ret = self->pid;

    // Fail if it leads a group already
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->pgid == self->pid && proc->state == PROC_ALIVE) {
            ret = -EPERM; // already leads a group
            break;
        }
    }

    // Make a session and a group of its own
    if (ret > 0) {
        self->sid = self->pgid = self->pid;
        self->ctty = nullptr;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    return ret;
}

pid_t proc_getsid(pid_t pid) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *proc = pid ? proc_find_locked(pid) : curproc();
    pid_t sid = proc ? proc->sid : -ESRCH;
    spin_unlock_irqrestore(&sched_lock, flags);
    return sid;
}

// Orphaned: no member has a parent in another group of the same session.
bool is_pgrp_orphaned_locked(pid_t pgid) {
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->pgid != pgid || proc->state != PROC_ALIVE) {
            continue;
        }
        struct proc *parent = proc->parent;
        if (parent && parent->state == PROC_ALIVE && parent->pgid != pgid &&
            parent->sid == proc->sid) {
            return false;
        }
    }
    return true;
}

static bool has_stopped_member(pid_t pgid) {
    for (struct proc *proc = proc_list; proc; proc = proc->all_next) {
        if (proc->pgid == pgid && proc->state == PROC_ALIVE && proc->stopped) {
            return true;
        }
    }
    return false;
}

pid_t proc_getpgid(pid_t pid) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *proc = pid ? proc_find_locked(pid) : curproc();
    pid_t pgid = proc ? proc->pgid : -ESRCH;
    spin_unlock_irqrestore(&sched_lock, flags);
    return pgid;
}

// --- resource limits ---------------------------------------------------------

#define MIB (1ULL << 20)

void rlimit_init(struct proc *proc) {
    for (int i = 0; i < RLIM_NLIMITS; i++) {
        proc->limits[i] = (struct rlimit64){RLIM_INFINITY, RLIM_INFINITY};
    }
    proc->limits[RLIMIT_STACK] = (struct rlimit64){8 * MIB, RLIM_INFINITY};
    proc->limits[RLIMIT_CORE] = (struct rlimit64){0, RLIM_INFINITY};
    proc->limits[RLIMIT_NPROC] = (struct rlimit64){4096, 4096};
    proc->limits[RLIMIT_NOFILE] = (struct rlimit64){PROC_FD_MAX, PROC_FD_MAX};
    proc->limits[RLIMIT_MEMLOCK] = (struct rlimit64){8 * MIB, 8 * MIB};
    proc->limits[RLIMIT_NICE] = (struct rlimit64){0, 0};
    proc->limits[RLIMIT_RTPRIO] = (struct rlimit64){0, 0};
}

uint64_t rlimit_get(int which) { return curproc()->limits[which].cur; }

// Another process only for root, or for one with all our ids.
static bool can_set_limits(struct proc *self, struct proc *target) {
    struct cred *own_cred = &self->cred, *target_cred = &target->cred;
    return own_cred->euid == 0 || (own_cred->ruid == target_cred->ruid &&
                                   own_cred->ruid == target_cred->euid &&
                                   own_cred->ruid == target_cred->suid &&
                                   own_cred->rgid == target_cred->rgid &&
                                   own_cred->rgid == target_cred->egid &&
                                   own_cred->rgid == target_cred->sgid);
}

long sys_prlimit64(long pid, long which, const struct rlimit64 *user_new,
                   struct rlimit64 *user_old) {
    if (which < 0 || which >= RLIM_NLIMITS) {
        return -EINVAL;
    }
    struct rlimit64 new_limit;
    if (user_new &&
        copy_from_user(&new_limit, user_new, sizeof(new_limit)) != 0) {
        return -EFAULT;
    }
    if (user_new && new_limit.cur > new_limit.max) {
        return -EINVAL;
    }
    struct proc *self = curproc();
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *target = pid ? proc_find_locked(pid) : self;
    long err = 0;
    if (!target) {
        err = -ESRCH;
        // ourselves we may always
    } else if (target != self && !can_set_limits(self, target)) {
        err = -EPERM;
    }
    struct rlimit64 old_limit =
        target ? target->limits[which] : (struct rlimit64){0};
    if (!err && user_new) {
        if (new_limit.max > old_limit.max && self->cred.euid != 0) {
            err = -EPERM;
        } else if (which == RLIMIT_NOFILE && new_limit.max > PROC_FD_MAX) {
            err = -EPERM; // the table has no more
        } else {
            target->limits[which] = new_limit;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    if (!err && user_old &&
        copy_to_user(user_old, &old_limit, sizeof(old_limit)) != 0) {
        err = -EFAULT;
    }
    return err;
}

long sys_getrlimit(long which, struct rlimit64 *user_old) {
    return sys_prlimit64(0, which, nullptr, user_old);
}

long sys_setrlimit(long which, const struct rlimit64 *user_new) {
    return sys_prlimit64(0, which, user_new, nullptr);
}

#define THREAD_REQUIRED_FLAGS                                                  \
    (CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD)
#define THREAD_OPTIONAL_FLAGS                                                  \
    (CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID |                      \
     CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID | CLONE_DETACHED)
#define FORK_OPTIONAL_FLAGS                                                    \
    (CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID)

// Threads, or a fork; vfork is a fork, the parent not waiting.
long sys_clone(unsigned long flags, uintptr_t sp, int *user_parent_tid,
               int *user_child_tid, uintptr_t tls) {
    // A thread
    if (flags & CLONE_THREAD) {
        if ((flags & THREAD_REQUIRED_FLAGS) != THREAD_REQUIRED_FLAGS ||
            (flags & ~(unsigned long)(THREAD_REQUIRED_FLAGS |
                                      THREAD_OPTIONAL_FLAGS | 0xff))) {
            return -EINVAL;
        }
        return proc_clone_thread(flags, sp, user_parent_tid, user_child_tid,
                                 tls);
    }

    // Otherwise do only what fork does
    unsigned long rest = flags & ~(unsigned long)0xff;
    if (rest == (CLONE_VM | CLONE_VFORK)) {
        rest = 0;
    }
    if ((rest & ~(unsigned long)FORK_OPTIONAL_FLAGS) ||
        ((flags & 0xff) != SIGCHLD)) {
        return -EINVAL; // only what fork itself can do
    }
    if (sp) {
        return -EINVAL; // a new stack only makes sense with shared memory
    }

    // Fork
    pid_t pid = proc_fork();
    if (pid > 0 && (flags & CLONE_PARENT_SETTID) &&
        copy_to_user(user_parent_tid, &pid, sizeof(pid)) != 0) {
        return -EFAULT;
    }
    return pid;
}

#define RUSAGE_SIZE 144 // struct rusage

long sys_wait4(long pid, int *user_status, long options, void *user_rusage) {
    // Check the options
    if (options & ~(long)(WNOHANG | WUNTRACED | WCONTINUED) ||
        pid == INT32_MIN) {
        return -EINVAL;
    }
    if (user_status && uaccess_fault_in(user_status, sizeof(int), true) != 0) {
        return -EFAULT;
    }

    // Wait
    int status = 0;
    char rusage[RUSAGE_SIZE] = {0};
    pid_t child_pid =
        proc_wait(pid, &status, (int)options | WEXITED, nullptr, rusage);

    // Copy the status and usage out
    if (child_pid > 0 && user_status) {
        copy_to_user(user_status, &status, sizeof(status));
    }
    if (child_pid >= 0 && user_rusage &&
        copy_to_user(user_rusage, rusage, sizeof(rusage)) != 0) {
        return -EFAULT;
    }
    return child_pid;
}

#define P_ALL  0
#define P_PID  1
#define P_PGID 2

long sys_waitid(long idtype, long id, struct siginfo *user_info, long options,
                void *user_rusage) {
    // Check the options
    long allowed = WNOHANG | WUNTRACED | WEXITED | WCONTINUED | WNOWAIT;
    if ((options & ~allowed) ||
        !(options & (WEXITED | WUNTRACED | WCONTINUED))) {
        return -EINVAL;
    }

    // Find whom to wait for, as idtype says
    pid_t pid;
    switch (idtype) {
    case P_ALL:
        pid = -1;
        break;
    case P_PID:
        if (id <= 0 || id > INT32_MAX) {
            return -EINVAL;
        }
        pid = id;
        break;
    case P_PGID:
        if (id < 0 || id > INT32_MAX) {
            return -EINVAL;
        }
        pid = id ? -id : 0;
        break;
    default:
        return -EINVAL;
    }

    // Wait
    struct siginfo info = {0};
    char rusage[RUSAGE_SIZE] = {0};
    pid_t child_pid = proc_wait(pid, nullptr, options, &info, rusage);
    if (child_pid < 0) {
        return child_pid;
    }
    // WNOHANG with nothing yet leaves si_pid 0, as POSIX says.
    if (user_info && copy_to_user(user_info, &info, sizeof(info)) != 0) {
        return -EFAULT;
    }
    if (user_rusage && copy_to_user(user_rusage, rusage, sizeof(rusage)) != 0) {
        return -EFAULT;
    }
    return 0;
}

long sys_getpid() { return curproc()->pid; }

long sys_getppid() {
    struct proc *parent = curproc()->parent;
    return parent ? parent->pid : 0;
}

long sys_gettid() { return curthread->user_tid; }

long sys_set_tid_address(int *user_child_tid) {
    curthread->clear_tid = (uintptr_t)user_child_tid;
    return curthread->user_tid;
}

[[noreturn]] void sys_exit(long code) {
    proc_thread_exit(W_EXITCODE((int)code));
}

[[noreturn]] void sys_exit_group(long code) {
    proc_exit(W_EXITCODE((int)code));
}
