#include <stddef.h>
#include <stdint.h>

#include <blk.h>
#include <cmdline.h>
#include <errno.h>
#include <ipc.h>
#include <kbuf.h>
#include <kmalloc.h>
#include <kstring.h>
#include <ktime.h>
#include <memcmp.h>
#include <memcpy.h>
#include <panic.h>
#include <proc.h>
#include <procfs.h>
#include <sched.h>
#include <spinlock.h>
#include <thread.h>
#include <tty.h>
#include <uaccess.h>
#include <vfs.h>
#include <vm.h>

#include "../mm/pmm.h"
#include "pmap.h"

// /proc: a directory for each process, and what the system has, as text made at
// each read.

#define COUNT(array) (sizeof(array) / sizeof *(array))

// --- the inode numbers -------------------------------------------------------

// A file's number says what it is. Below 16, one of these:
enum {
    ROOT_INO = 1,
    MOUNTS_INO,
    MEMINFO_INO,
    CMDLINE_INO,
    PARTITIONS_INO,
    SELF_INO,
    SYSRQ_INO,
    SYSVIPC_INO,
    SHM_INO,
    SEM_INO,
    MSG_INO,
    NET_INO,
};

// Then the processes: 16 times the process ID, and one of these.
enum process_file { PROCESS_DIR, STATUS_FILE, CMDLINE_FILE, FDS_FILE };
#define FIRST_PROCESS_INO 16

// Then the files of /proc/net, past any process's.
#define FIRST_NET_INO (1ull << 40)

static uint64_t make_process_ino(pid_t pid, enum process_file file) {
    return (uint64_t)pid * 16 + file;
}
static pid_t get_pid(uint64_t ino) { return ino / 16; }
static enum process_file get_process_file(uint64_t ino) { return ino % 16; }

static bool is_process_ino(uint64_t ino) {
    return ino >= FIRST_PROCESS_INO && ino < FIRST_NET_INO;
}

// --- the directories ---------------------------------------------------------

struct entry {
    const char *name;
    uint64_t ino;
    uint8_t type;
};

static const struct entry root_entries[] = {
    {"mounts", MOUNTS_INO, DT_REG},
    {"sysvipc", SYSVIPC_INO, DT_DIR},
    {"self", SELF_INO, DT_LNK},
    {"meminfo", MEMINFO_INO, DT_REG},
    {"net", NET_INO, DT_DIR},
    {"cmdline", CMDLINE_INO, DT_REG},
    {"partitions", PARTITIONS_INO, DT_REG},
    {"sysrq-trigger", SYSRQ_INO, DT_CHR},
};

// Their numbers are added to the directory's.
static const struct entry process_entries[] = {
    {"status", STATUS_FILE, DT_REG},
    {"cmdline", CMDLINE_FILE, DT_REG},
    {"fds", FDS_FILE, DT_REG},
};

static const struct entry sysvipc_entries[] = {
    {"shm", SHM_INO, DT_REG},
    {"sem", SEM_INO, DT_REG},
    {"msg", MSG_INO, DT_REG},
};

static const struct entry net_entries[] = {
    {"dev", FIRST_NET_INO, DT_REG},
    {"route", FIRST_NET_INO + 1, DT_REG},
    {"arp", FIRST_NET_INO + 2, DT_REG},
};

// The index-th entry with a fixed name in a directory. False past the last.
static bool get_entry(uint64_t dir_ino, uint64_t index, struct entry *out) {
    const struct entry *entries;
    size_t count;
    switch (dir_ino) {
    case ROOT_INO:
        entries = root_entries, count = COUNT(root_entries);
        break;
    case SYSVIPC_INO:
        entries = sysvipc_entries, count = COUNT(sysvipc_entries);
        break;
    case NET_INO:
        entries = net_entries, count = COUNT(net_entries);
        break;
    default:
        entries = process_entries, count = COUNT(process_entries);
        break;
    }
    if (index >= count) {
        return false;
    }
    *out = entries[index];
    if (is_process_ino(dir_ino)) {
        out->ino += dir_ino;
    }
    return true;
}

static bool parse_pid(const char *name, size_t len, pid_t *pid) {
    constexpr int max = 100000000; // times 10 it still fits an int64_t
    int64_t value = 0;
    for (size_t i = 0; i < len; i++) {
        if (name[i] < '0' || name[i] > '9' || value > max) {
            return false;
        }
        value = value * 10 + (name[i] - '0');
    }
    *pid = value;
    return value > 0;
}

static bool has_process(pid_t pid) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    bool found = proc_find_locked(pid) != nullptr;
    spin_unlock_irqrestore(&sched_lock, flags);
    return found;
}

static int procfs_lookup(struct vnode *dir, const char *name, size_t len,
                         uint64_t *ino) {
    // No directory here is deeper than one below /proc
    if (len == 2 && memcmp(name, "..", 2) == 0) {
        *ino = ROOT_INO;
        return 0;
    }

    // Look among the fixed names
    struct entry entry;
    for (uint64_t i = 0; get_entry(dir->ino, i, &entry); i++) {
        if (strlen(entry.name) == len && memcmp(entry.name, name, len) == 0) {
            *ino = entry.ino;
            return 0;
        }
    }

    // In /proc, it may be a process
    pid_t pid;
    if (dir->ino == ROOT_INO && parse_pid(name, len, &pid) &&
        has_process(pid)) {
        *ino = make_process_ino(pid, PROCESS_DIR);
        return 0;
    }
    return -ENOENT;
}

static void fill_dirent(struct vfs_dirent *out, uint64_t ino, uint8_t type,
                        const char *name) {
    out->ino = ino;
    out->type = type;
    memcpy(out->name, name, strlen(name) + 1);
}

// The directory of the index-th process in the list. False past the last.
static bool get_process(uint64_t index, struct vfs_dirent *out) {
    // Find the process
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    const struct proc *proc = proc_list;
    while (proc && index > 0) {
        proc = proc->all_next;
        index--;
    }
    pid_t pid = proc ? proc->pid : 0;
    spin_unlock_irqrestore(&sched_lock, flags);
    if (pid == 0) {
        return false;
    }

    // Its number is the name
    char name[16];
    struct kbuf buf = {.text = name, .size = sizeof name};
    kbuf_printf(&buf, "%d%c", pid, '\0');
    fill_dirent(out, make_process_ino(pid, PROCESS_DIR), DT_DIR, name);
    return true;
}

static int procfs_readdir(struct vnode *dir, uint64_t *pos,
                          struct vfs_dirent *out) {
    // . and .. come first, then the fixed names, and in /proc the processes
    struct entry entry;
    if (*pos == 0) {
        fill_dirent(out, dir->ino, DT_DIR, ".");
    } else if (*pos == 1) {
        fill_dirent(out, ROOT_INO, DT_DIR, "..");
    } else if (get_entry(dir->ino, *pos - 2, &entry)) {
        fill_dirent(out, entry.ino, entry.type, entry.name);
    } else if (dir->ino != ROOT_INO ||
               !get_process(*pos - 2 - COUNT(root_entries), out)) {
        return 0;
    }
    (*pos)++;
    return 1;
}

// --- a process's files: sched_lock is held -----------------------------------

static bool is_running(const struct thread *thread) {
    return thread->state == THREAD_RUNNING || thread->state == THREAD_READY;
}

static char get_state_letter(const struct proc *proc) {
    if (proc->state == PROC_ZOMBIE) {
        return 'Z';
    }
    if (proc->stopped) {
        return 'T';
    }
    for (const struct thread *thread = proc->threads; thread;
         thread = thread->proc_next) {
        if (is_running(thread)) {
            return 'R';
        }
    }
    return 'S';
}

static void write_terminal(struct kbuf *buf, const struct tty *tty) {
    if (!tty) {
        kbuf_printf(buf, "tty -\n");
    } else if (tty == tty_get_fb()) {
        kbuf_printf(buf, "tty console\n");
    } else if (tty == tty_get_serial()) {
        kbuf_printf(buf, "tty ttyS0\n");
    } else {
        kbuf_printf(buf, "tty pts/%d\n", tty->index);
    }
}

static const struct vm_area *get_first_area(const struct proc *proc) {
    return proc->vm ? proc->vm->areas : nullptr;
}

static void write_memory(struct kbuf *buf, const struct proc *proc) {
    uint64_t reserved = 0;
    for (const struct vm_area *area = get_first_area(proc); area;
         area = area->next) {
        reserved += area->end - area->start;
    }
    uint64_t resident = proc->vm ? proc->vm->pmap->resident * PAGE_SIZE : 0;
    kbuf_printf(buf, "vsize %lu\nrss %lu\n", reserved, resident);
}

// Its number, its state (R running, r waiting for a CPU, S asleep), where it
// sleeps, and its signals: pending and blocked.
static void write_thread(struct kbuf *buf, const struct thread *thread) {
    char state = 'S';
    if (is_running(thread)) {
        state = thread->state == THREAD_RUNNING ? 'R' : 'r';
    }
    kbuf_printf(buf, "thread %d %c %016lx %016lx %016lx\n", thread->user_tid, state,
                thread->wchan, thread->sig.pending, thread->sig.blocked);
}

static void write_status(struct kbuf *buf, const struct proc *proc) {
    // Say who it is
    kbuf_printf(buf, "name ");
    kbuf_put_last(buf, proc->name);
    kbuf_printf(buf, "\nstate %c\n", get_state_letter(proc));
    kbuf_printf(buf, "pid %d\n", proc->pid);
    kbuf_printf(buf, "ppid %d\n", proc->parent ? proc->parent->pid : 0);
    kbuf_printf(buf, "pgid %d\n", proc->pgid);
    kbuf_printf(buf, "sid %d\n", proc->sid);
    kbuf_printf(buf, "uid %u\neuid %u\n", proc->cred.ruid, proc->cred.euid);
    kbuf_printf(buf, "gid %u\negid %u\n", proc->cred.rgid, proc->cred.egid);
    write_terminal(buf, proc->ctty);

    // Say what it uses
    constexpr uint64_t ns_per_ms = 1000000;
    kbuf_printf(buf, "nice %d\n", proc->nice);
    kbuf_printf(buf, "threads %d\n", proc->thread_count);
    kbuf_printf(buf, "cpu_ms %lu\n", time_get_proc_cpu(proc) / ns_per_ms);
    kbuf_printf(buf, "start %ld\n", proc->start_time);
    write_memory(buf, proc);
    for (const struct thread *thread = proc->threads; thread;
         thread = thread->proc_next) {
        write_thread(buf, thread);
    }
}

// The device and the inode number, which make a file the only one.
static void write_file_id(struct kbuf *buf, const struct vnode *vnode) {
    kbuf_printf(buf, "%u %lu\n", vnode->fs->dev, vnode->ino);
}

// The files it uses: by its descriptors, as its working directory, and mapped
// in its memory.
static void write_fds(struct kbuf *buf, struct proc *proc) {
    uint64_t flags =
        spin_lock_irqsave(&proc->files_lock); // against close and chdir
    for (int fd = 0; fd < PROC_FD_MAX; fd++) {
        const struct file *file = proc->fds[fd];
        if (!file) {
            continue;
        }
        kbuf_printf(buf, "%d ", fd);
        if (file->vnode) {
            write_file_id(buf, file->vnode);
        } else {
            kbuf_printf(buf, "- -\n"); // a pipe or a socket
        }
    }
    if (proc->cwd) {
        kbuf_printf(buf, "cwd ");
        write_file_id(buf, proc->cwd);
    }
    spin_unlock_irqrestore(&proc->files_lock, flags);

    for (const struct vm_area *area = get_first_area(proc); area;
         area = area->next) {
        if (area->vnode) {
            kbuf_printf(buf, "map ");
            write_file_id(buf, area->vnode);
        }
    }
}

static void write_process_file(struct kbuf *buf, uint64_t ino) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    struct proc *proc = proc_find_locked(get_pid(ino));
    if (proc) {
        switch (get_process_file(ino)) {
        case STATUS_FILE:
            write_status(buf, proc);
            break;
        case FDS_FILE:
            write_fds(buf, proc);
            break;
        case CMDLINE_FILE:
            for (size_t i = 0; i < proc->cmdline_len; i++) {
                kbuf_put_char(buf, proc->cmdline[i]);
            }
            break;
        case PROCESS_DIR:
            break;
        }
    }
    spin_unlock_irqrestore(&sched_lock, flags);
}

static void write_partitions(struct kbuf *buf) {
    kbuf_printf(buf, "major minor  #blocks  name\n\n");
    const struct blkdev *dev;
    for (int i = 0; (dev = blk_get_device(i)); i++) {
        int major = dev->parent_disk ? 259 : 254;
        kbuf_printf(buf, "%d %d %lu %s\n", major, i, dev->sectors / 2,
                    dev->name);
    }
}

static void write_meminfo(struct kbuf *buf) {
    constexpr uint64_t page_kib = PAGE_SIZE / 1024;
    uint64_t cache = blk_get_cache_size() / 1024;
    kbuf_printf(buf, "total %lu\n", pmm_count_total_pages() * page_kib);
    kbuf_printf(buf, "free %lu\n", pmm_count_free_pages() * page_kib);
    kbuf_printf(buf, "cache %lu\n", cache);
}

static void write_file(struct kbuf *buf, uint64_t ino) {
    if (is_process_ino(ino)) {
        write_process_file(buf, ino);
        return;
    }
    if (ino >= FIRST_NET_INO) {
        return;
    }
    switch (ino) {
    case MOUNTS_INO:
        vfs_report_mounts(buf);
        break;
    case MEMINFO_INO:
        write_meminfo(buf);
        break;
    case CMDLINE_INO:
        kbuf_printf(buf, "%s\n", cmdline_get());
        break;
    case PARTITIONS_INO:
        write_partitions(buf);
        break;
    case SHM_INO:
        ipc_report_segments(buf);
        break;
    case SEM_INO:
        ipc_report_semaphores(buf);
        break;
    case MSG_INO:
        ipc_report_messages(buf);
        break;
    }
}

static long procfs_read(struct vnode *vnode, void *dest, size_t size,
                        uint64_t offset) {
    // Make the whole file
    constexpr size_t max_file_size = 16384;
    struct kbuf buf = {.text = kmalloc(max_file_size), .size = max_file_size};
    if (!buf.text) {
        return -ENOMEM;
    }
    write_file(&buf, vnode->ino);

    // Copy out the part asked for
    size_t count = 0;
    if (offset < buf.len) {
        size_t left = buf.len - offset;
        count = left < size ? left : size;
        memcpy(dest, buf.text + offset, count);
    }
    kfree(buf.text);
    return count;
}

// --- the other operations ----------------------------------------------------

// self: a link to the directory of the process that reads it.
static long procfs_readlink(struct vnode *, char *dest, size_t size) {
    struct kbuf buf = {.text = dest, .size = size};
    kbuf_printf(&buf, "%d", curproc()->pid);
    return buf.len;
}

static void set_dir_mode(struct vnode *vnode) {
    vnode->mode = S_IFDIR | 0555;
    vnode->nlink = 2; // its name, and its own .
}

// Give a process's file its owner and time.
static int fill_process_vnode(struct vnode *vnode, uint64_t ino) {
    uint64_t flags = spin_lock_irqsave(&sched_lock);
    const struct proc *proc = proc_find_locked(get_pid(ino));
    if (proc) {
        vnode->uid = proc->cred.euid;
        vnode->gid = proc->cred.egid;
        vnode->mtime = proc->start_time;
        vnode->ctime = proc->start_time;
    }
    spin_unlock_irqrestore(&sched_lock, flags);
    if (!proc) {
        return -ENOENT;
    }
    if (get_process_file(ino) == PROCESS_DIR) {
        set_dir_mode(vnode);
    }
    return 0;
}

static int procfs_vget(struct fs *, uint64_t ino, struct vnode *vnode) {
    // Make it a file made just now, which all may read
    int64_t now = time_get_real() / NSEC;
    vnode->atime = now;
    vnode->mtime = now;
    vnode->ctime = now;
    vnode->nlink = 1;
    vnode->mode = S_IFREG | 0444;

    // Set what is different about this one
    if (is_process_ino(ino)) {
        return fill_process_vnode(vnode, ino);
    }
    switch (ino) {
    case ROOT_INO:
    case SYSVIPC_INO:
    case NET_INO:
        set_dir_mode(vnode);
        break;
    case SELF_INO:
        vnode->mode = S_IFLNK | 0777;
        break;
    case SYSRQ_INO:
        vnode->mode = S_IFCHR | 0200;
        break;
    }
    return 0;
}

// Linux's sysrq-trigger, with one of its requests: c crashes the kernel, to try
// a panic. It is a device, so that procfs itself is never written to.
static long sysrq_write(struct file *, const void *ubuf, size_t size) {
    char request;
    if (size > 0 && copy_from_user(&request, ubuf, 1) == 0 && request == 'c') {
        panic("sysrq: crash asked for");
    }
    return size;
}

static long sysrq_read(struct file *, void *, size_t) {
    return -EIO;
} // as Linux

static const struct file_ops sysrq_ops = {.read = sysrq_read,
                                          .write = sysrq_write};

static int procfs_open(struct vnode *vnode, int flags, struct file **out) {
    if (vnode->ino != SYSRQ_INO) {
        return -ENXIO;
    }
    if (curproc()->cred.euid != 0) {
        return -EPERM;
    }
    *out = file_create(&sysrq_ops, flags, nullptr);
    return *out ? 0 : -ENOMEM;
}

static void procfs_get_usage(struct fs *, struct fs_usage *usage) {
    constexpr int linux_procfs = 0x9fa0; // the number Linux knows it by
    *usage = (struct fs_usage){.magic = linux_procfs, .bsize = PAGE_SIZE};
}

static const struct vnode_ops procfs_vops = {
    .lookup = procfs_lookup,
    .readdir = procfs_readdir,
    .read = procfs_read,
    .readlink = procfs_readlink,
};

static const struct fs_ops procfs_ops = {
    .vget = procfs_vget,
    .get_usage = procfs_get_usage,
    .open = procfs_open,
};

struct fs *procfs_create(void) {
    struct fs *fs = kmalloc(sizeof(*fs));
    if (fs) {
        *fs = (struct fs){
            .ops = &procfs_ops,
            .vops = &procfs_vops,
            .name = "procfs",
            .root_ino = ROOT_INO,
        };
    }
    return fs;
}
