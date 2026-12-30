#include <stddef.h>
#include <stdint.h>

#include <cred.h>
#include <errno.h>
#include <ipc.h>
#include <kbuf.h>
#include <kmalloc.h>
#include <ktime.h>
#include <memset.h>
#include <proc.h>
#include <sched.h>
#include <spinlock.h>
#include <uaccess.h>
#include <vfs.h>
#include <vm.h>
#include <vobj.h>
#include <waitq.h>

#include "../mm/pmm.h"

#define SLOT_COUNT 256

#define SHMMAX (1ul << 40)
#define SEMMSL 250
#define SEMOPM 500
#define SEMVMX 32767
#define MSGMAX 8192
#define MSGMNB 16384

#define SHM_RDONLY 010000
#define SHM_RND    020000
#define SHM_REMAP  040000
#define SHM_EXEC   0100000
#define SHM_LOCK   11
#define SHM_UNLOCK 12

#define SEM_UNDO 0x1000
#define GETPID   11
#define GETVAL   12
#define GETALL   13
#define GETNCNT  14
#define GETZCNT  15
#define SETVAL   16
#define SETALL   17

#define MSG_NOERROR 010000
#define MSG_EXCEPT  020000

/*
 * Common
 */

struct ipc_object {
    int id;
    struct k_ipc_perm perm;
};

struct ipc_table {
    struct ipc_object *objects[SLOT_COUNT];
    uint16_t sequences[SLOT_COUNT];
};

static int64_t get_seconds() { return time_get_real() / 1'000'000'000; }

static bool is_owner(const struct k_ipc_perm *perm) {
    uid_t euid = curproc()->cred.euid;
    return euid == 0 || euid == perm->uid || euid == perm->cuid;
}

static bool is_allowed(const struct k_ipc_perm *perm, uint32_t wanted) {
    if (curproc()->cred.euid == 0) {
        return true;
    }
    const struct cred *cred = &curproc()->cred;
    uint32_t bits = perm->mode;
    if (is_owner(perm)) {
        bits >>= 6;
    } else if (cred_is_in_group(cred, perm->gid, false) ||
               cred_is_in_group(cred, perm->cgid, false)) {
        bits >>= 3;
    }
    return (bits & wanted) == wanted;
}

static struct ipc_object *find_object(const struct ipc_table *table, long id) {
    if (id < 0) {
        return nullptr;
    }
    struct ipc_object *object = table->objects[id % SLOT_COUNT];
    return object && object->id == id ? object : nullptr;
}

static struct ipc_object *find_allowed(const struct ipc_table *table, long id,
                                       uint32_t wanted, int *err) {
    struct ipc_object *object = find_object(table, id);
    if (object && is_allowed(&object->perm, wanted)) {
        return object;
    }
    *err = object ? -EACCES : -EINVAL;
    return nullptr;
}

static struct ipc_object *find_owned(const struct ipc_table *table, long id,
                                     int *err) {
    struct ipc_object *object = find_object(table, id);
    if (object && is_owner(&object->perm)) {
        return object;
    }
    *err = object ? -EPERM : -EINVAL;
    return nullptr;
}

static struct ipc_object *find_again(const struct ipc_table *table, long id,
                                     uint32_t wanted, int *err) {
    struct ipc_object *object = find_allowed(table, id, wanted, err);
    if (!object && *err == -EINVAL) {
        *err = -EIDRM;
    }
    return object;
}

static struct ipc_object *find_key(const struct ipc_table *table, int32_t key) {
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        struct ipc_object *object = table->objects[slot];
        if (object && object->perm.key == key) {
            return object;
        }
    }
    return nullptr;
}

static int look_up(const struct ipc_table *table, int32_t key, long flags,
                   struct ipc_object **found) {
    *found = key == IPC_PRIVATE ? nullptr : find_key(table, key);
    if (!*found) {
        return key == IPC_PRIVATE || (flags & IPC_CREAT) ? 0 : -ENOENT;
    }
    if ((flags & IPC_CREAT) && (flags & IPC_EXCL)) {
        return -EEXIST;
    }
    uint32_t wanted = (flags & 0444 ? R_OK : 0) | (flags & 0222 ? W_OK : 0);
    return is_allowed(&(*found)->perm, wanted) ? 0 : -EACCES;
}

static int add_object(struct ipc_table *table, struct ipc_object *object,
                      int32_t key, long flags) {
    // Find a free slot
    int slot = 0;
    while (slot < SLOT_COUNT && table->objects[slot]) {
        slot++;
    }
    if (slot == SLOT_COUNT) {
        return -ENOSPC;
    }

    // Fill in
    const struct cred *cred = &curproc()->cred;
    uint16_t sequence = (table->sequences[slot] + 1) & 0x7fff;
    table->sequences[slot] = sequence;
    table->objects[slot] = object;
    object->id = sequence * SLOT_COUNT + slot;
    object->perm = (struct k_ipc_perm){.key = key,
                                       .uid = cred->euid,
                                       .gid = cred->egid,
                                       .cuid = cred->euid,
                                       .cgid = cred->egid,
                                       .mode = flags & 0777,
                                       .seq = sequence};
    return object->id;
}

static void remove_object(struct ipc_table *table,
                          const struct ipc_object *object) {
    table->objects[object->id % SLOT_COUNT] = nullptr;
}

static void change_perm(struct k_ipc_perm *perm,
                        const struct k_ipc_perm *new_perm) {
    perm->uid = new_perm->uid;
    perm->gid = new_perm->gid;
    perm->mode = (perm->mode & ~0777U) | (new_perm->mode & 0777);
}

static int wait_on(struct waitq *wait_queue, uint64_t deadline) {
    if (!deadline) {
        return waitq_sleep_intr(wait_queue);
    }
    int err = sleep_until(wait_queue, deadline);
    return err == -ETIMEDOUT ? -EAGAIN : err;
}

static void *allocate_zeroed(size_t size) {
    void *memory = kmalloc(size);
    if (memory) {
        memset(memory, 0, size);
    }
    return memory;
}

/*
 * Shared memory
 */

struct segment {
    struct ipc_object object;
    size_t size;
    struct vobj *memory;
    int32_t creator_pid, last_pid;
    int64_t attach_time, detach_time, change_time;
    bool is_removed;
};

static struct ipc_table segments;

static struct segment *find_segment(long id) {
    return (struct segment *)find_object(&segments, id);
}

static struct segment *take_unused_segment_locked() {
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        struct segment *segment = (struct segment *)segments.objects[slot];
        if (segment && segment->is_removed &&
            vobj_count_attachments(segment->memory) == 0) {
            remove_object(&segments, &segment->object);
            return segment;
        }
    }
    return nullptr;
}

static void free_segment(struct segment *segment) {
    if (segment) {
        vobj_put(segment->memory);
        kfree(segment);
    }
}

static void free_unused_segments() {
    struct segment *segment;
    do {
        uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
        segment = take_unused_segment_locked();
        spin_unlock_irqrestore(&sched_lock, irq_flags);
        free_segment(segment);
    } while (segment);
}

static struct segment *create_segment(size_t size) {
    struct segment *segment = allocate_zeroed(sizeof(*segment));
    if (!segment) {
        return nullptr;
    }
    segment->memory = vobj_create(nullptr);
    if (!segment->memory) {
        kfree(segment);
        return nullptr;
    }
    segment->size = size;
    segment->creator_pid = curproc()->pid;
    segment->change_time = get_seconds();
    return segment;
}

long sys_shmget(int32_t key, size_t size, long flags) {
    free_unused_segments();

    // Make new one before lock
    struct segment *new_segment = create_segment(size);
    if (!new_segment) {
        return -ENOMEM;
    }

    // Look for the key
    struct ipc_object *found;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    long result = look_up(&segments, key, flags, &found);
    if (result == 0 && found) {
        result = size > ((struct segment *)found)->size ? -EINVAL : found->id;
    } else if (result == 0) {
        // Add new one
        bool is_size_good = size > 0 && size <= SHMMAX;
        result = is_size_good
                     ? add_object(&segments, &new_segment->object, key, flags)
                     : -EINVAL;
        if (result >= 0) {
            new_segment = nullptr;
        }
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);

    // Free if not used
    free_segment(new_segment);
    return result;
}

static int ref_memory(long id, uint32_t wanted, struct vobj **memory,
                      size_t *size) {
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct segment *segment =
        (struct segment *)find_allowed(&segments, id, wanted, &err);
    if (segment && segment->is_removed) {
        err = -EINVAL;
    } else if (segment) {
        *memory = vobj_ref(segment->memory);
        *size = segment->size;
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return err;
}

long sys_shmat(long id, uintptr_t addr, long flags) {
    // Round address down
    if (addr % PAGE_SIZE != 0) {
        if (!(flags & SHM_RND)) {
            return -EINVAL;
        }
        addr -= addr % PAGE_SIZE;
    }

    // Find segment
    bool is_read_only = flags & SHM_RDONLY;
    struct vobj *memory;
    size_t size;
    int err = ref_memory(id, is_read_only ? R_OK : R_OK | W_OK, &memory, &size);
    if (err) {
        return err;
    }

    // Map it
    int prot = PROT_READ | (is_read_only ? 0 : PROT_WRITE) |
               (flags & SHM_EXEC ? PROT_EXEC : 0);
    long result = vm_attach(memory, addr, size, prot, flags & SHM_REMAP);
    vobj_put(memory);

    // Update segment
    if (result >= 0) {
        uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
        struct segment *segment = find_segment(id);
        if (segment) {
            segment->attach_time = get_seconds();
            segment->last_pid = curproc()->pid;
        }
        spin_unlock_irqrestore(&sched_lock, irq_flags);
    }
    return result;
}

static struct segment *find_segment_of_locked(const struct vobj *memory) {
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        struct segment *segment = (struct segment *)segments.objects[slot];
        if (segment && segment->memory == memory) {
            return segment;
        }
    }
    return nullptr;
}

static bool is_segment(struct vobj *memory) {
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    bool is_found = find_segment_of_locked(memory);
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return is_found;
}

long sys_shmdt(uintptr_t addr) {
    // Unmap it
    struct vobj *memory;
    int err = vm_detach(addr, is_segment, &memory);
    if (err) {
        return err;
    }

    // Note who detached it, and when
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct segment *segment = find_segment_of_locked(memory);
    if (segment) {
        segment->detach_time = get_seconds();
        segment->last_pid = curproc()->pid;
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    free_unused_segments();
    return 0;
}

static long stat_segment(long id, struct k_shmid_ds *user_ds) {
    struct k_shmid_ds ds;
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct segment *segment =
        (struct segment *)find_allowed(&segments, id, R_OK, &err);
    if (segment) {
        ds = (struct k_shmid_ds){.shm_perm = segment->object.perm,
                                 .shm_segsz = segment->size,
                                 .shm_atime = segment->attach_time,
                                 .shm_dtime = segment->detach_time,
                                 .shm_ctime = segment->change_time,
                                 .shm_cpid = segment->creator_pid,
                                 .shm_lpid = segment->last_pid,
                                 .shm_nattch =
                                     vobj_count_attachments(segment->memory)};
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return err ? err : copy_to_user(user_ds, &ds, sizeof(ds));
}

static long change_segment(long id, const struct k_shmid_ds *user_ds) {
    struct k_shmid_ds ds;
    if (copy_from_user(&ds, user_ds, sizeof(ds)) != 0) {
        return -EFAULT;
    }
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct segment *segment = (struct segment *)find_owned(&segments, id, &err);
    if (segment) {
        change_perm(&segment->object.perm, &ds.shm_perm);
        segment->change_time = get_seconds();
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return err;
}

static long remove_segment(long id) {
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct segment *segment = (struct segment *)find_owned(&segments, id, &err);
    if (segment) {
        segment->is_removed = true;
        segment->object.perm.key = IPC_PRIVATE;
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    free_unused_segments();
    return err;
}

static long lock_segment(long id) {
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    bool is_found = find_segment(id);
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return is_found ? 0 : -EINVAL;
}

long sys_shmctl(long id, long command, void *user_ds) {
    switch (command) {
    case IPC_STAT:
        return stat_segment(id, user_ds);
    case IPC_SET:
        return change_segment(id, user_ds);
    case IPC_RMID:
        return remove_segment(id);
    case SHM_LOCK:
    case SHM_UNLOCK:
        return lock_segment(id);
    default:
        return -EINVAL;
    }
}

/*
 * Semaphores
 */

struct semaphore {
    int value;
    int32_t last_pid;
    int grow_waiter_count, zero_waiter_count;
};

struct undo {
    struct undo *next;
    struct proc *proc;
    int index;
    int amount;
};

struct semaphore_set {
    struct ipc_object object;
    int64_t operation_time, change_time;
    struct waitq waiters;
    struct undo *undos;
    int count;
    struct semaphore semaphores[];
};

struct operation {
    uint16_t index;
    int16_t change;
    int16_t flags;
};

struct batch {
    struct operation *operations;
    long count;
    bool changes_values;
    int max_index;
    struct undo *spare_undos;
};

static struct ipc_table semaphore_sets;

static struct semaphore_set *create_semaphore_set(int count) {
    struct semaphore_set *set = allocate_zeroed(
        sizeof(*set) + (size_t)count * sizeof(set->semaphores[0]));
    if (set) {
        set->count = count;
        set->change_time = get_seconds();
        waitq_init(&set->waiters);
    }
    return set;
}

long sys_semget(int32_t key, long count, long flags) {
    // Make new one before lock
    if (count < 0 || count > SEMMSL) {
        return -EINVAL;
    }
    struct semaphore_set *new_set = create_semaphore_set(count);
    if (!new_set) {
        return -ENOMEM;
    }

    // Look for the key
    struct ipc_object *found;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    long result = look_up(&semaphore_sets, key, flags, &found);
    if (result == 0 && found) {
        result = count > ((struct semaphore_set *)found)->count ? -EINVAL
                                                                : found->id;
    } else if (result == 0) {
        // Add new one
        result = count > 0
                     ? add_object(&semaphore_sets, &new_set->object, key, flags)
                     : -EINVAL;
        if (result >= 0) {
            new_set = nullptr;
        }
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);

    // Free if not used
    kfree(new_set);
    return result;
}

static void free_undos(struct undo *undos) {
    while (undos) {
        struct undo *next = undos->next;
        kfree(undos);
        undos = next;
    }
}

static void free_batch(struct batch *batch) {
    free_undos(batch->spare_undos);
    kfree(batch->operations);
}

static bool needs_undo(const struct operation *operation) {
    return (operation->flags & SEM_UNDO) && operation->change != 0;
}

static int read_batch(const void *user_operations, long count,
                      struct batch *batch) {
    // Copy operations from user
    size_t size = (size_t)count * sizeof(batch->operations[0]);
    batch->count = count;
    batch->operations = kmalloc(size);
    if (!batch->operations) {
        return -ENOMEM;
    }
    if (copy_from_user(batch->operations, user_operations, size) != 0) {
        return -EFAULT;
    }

    for (long i = 0; i < count; i++) {
        const struct operation *operation = &batch->operations[i];
        if (operation->change != 0) {
            batch->changes_values = true;
        }
        if (operation->index > batch->max_index) {
            batch->max_index = operation->index;
        }
        if (needs_undo(operation)) {
            struct undo *undo = kmalloc(sizeof(*undo));
            if (!undo) {
                return -ENOMEM;
            }
            undo->next = batch->spare_undos;
            batch->spare_undos = undo;
        }
    }
    return 0;
}

static int try_operations(struct semaphore_set *set, const struct batch *batch,
                          const struct operation **blocked) {
    // Try
    int err = 0;
    long done_count;
    for (done_count = 0; done_count < batch->count; done_count++) {
        const struct operation *operation = &batch->operations[done_count];
        struct semaphore *semaphore = &set->semaphores[operation->index];
        int value = semaphore->value + operation->change;
        bool must_wait = operation->change == 0 ? value != 0 : value < 0;
        if (must_wait) {
            *blocked = operation;
            err = -EAGAIN;
            break;
        }
        if (value > SEMVMX) {
            err = -ERANGE;
            break;
        }
        semaphore->value = value;
    }

    // Undo if failed
    if (err) {
        while (done_count > 0) {
            const struct operation *operation =
                &batch->operations[--done_count];
            set->semaphores[operation->index].value -= operation->change;
        }
    }
    return err;
}

static struct undo *get_undo(struct semaphore_set *set, struct proc *proc,
                             int index, struct undo **spare_undos) {
    for (struct undo *undo = set->undos; undo; undo = undo->next) {
        if (undo->proc == proc && undo->index == index) {
            return undo;
        }
    }
    struct undo *undo = *spare_undos;
    *spare_undos = undo->next;
    *undo = (struct undo){.next = set->undos, .proc = proc, .index = index};
    set->undos = undo;
    return undo;
}

static void finish_operations(struct semaphore_set *set, struct batch *batch) {
    struct proc *proc = curproc();
    for (long i = 0; i < batch->count; i++) {
        const struct operation *operation = &batch->operations[i];
        set->semaphores[operation->index].last_pid = proc->pid;
        if (needs_undo(operation)) {
            get_undo(set, proc, operation->index, &batch->spare_undos)
                ->amount -= operation->change;
        }
    }
    set->operation_time = get_seconds();
    waitq_wakeup_all(&set->waiters);
}

static int wait_for_change(struct semaphore_set *set,
                           const struct operation *blocked, uint64_t deadline) {
    struct semaphore *semaphore = &set->semaphores[blocked->index];
    int *waiter_count = blocked->change == 0 ? &semaphore->zero_waiter_count
                                             : &semaphore->grow_waiter_count;
    long id = set->object.id;
    ++*waiter_count;
    int err = wait_on(&set->waiters, deadline);
    if (find_object(&semaphore_sets, id)) {
        --*waiter_count;
    }
    return err;
}

static int do_batch_locked(long id, struct batch *batch, uint64_t deadline) {
    uint32_t wanted = batch->changes_values ? W_OK : R_OK;
    int err = 0;
    struct ipc_object *found = find_allowed(&semaphore_sets, id, wanted, &err);
    while (found) {
        // Try
        struct semaphore_set *set = (struct semaphore_set *)found;
        if (batch->max_index >= set->count) {
            return -EFBIG;
        }
        const struct operation *blocked;
        err = try_operations(set, batch, &blocked);
        if (!err) {
            finish_operations(set, batch);
            return 0;
        }

        // Wait if needed and try again
        if (err != -EAGAIN || (blocked->flags & IPC_NOWAIT)) {
            return err;
        }
        err = wait_for_change(set, blocked, deadline);
        if (err) {
            return err;
        }
        found = find_again(&semaphore_sets, id, wanted, &err);
    }
    return err;
}

long sys_semtimedop(long id, const void *user_operations, long count,
                    const struct k_timespec *user_timeout) {
    // Copy from user
    if (count < 1) {
        return -EINVAL;
    }
    if (count > SEMOPM) {
        return -E2BIG;
    }
    uint64_t deadline = 0;
    if (user_timeout) {
        int64_t timeout;
        int err = copy_timespec_in(user_timeout, &timeout);
        if (err) {
            return err;
        }
        deadline = time_get_mono() + (uint64_t)timeout;
    }
    struct batch batch = {0};
    int err = read_batch(user_operations, count, &batch);

    // Do it
    if (!err) {
        uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
        err = do_batch_locked(id, &batch, deadline);
        spin_unlock_irqrestore(&sched_lock, irq_flags);
    }
    free_batch(&batch);
    return err;
}

#define ALL_SEMAPHORES (-1)

static struct undo *take_undos(struct semaphore_set *set, int index) {
    struct undo *taken = nullptr;
    struct undo **link = &set->undos;
    while (*link) {
        struct undo *undo = *link;
        if (index == ALL_SEMAPHORES || undo->index == index) {
            *link = undo->next;
            undo->next = taken;
            taken = undo;
        } else {
            link = &undo->next;
        }
    }
    return taken;
}

static long stat_semaphore_set(long id, struct k_semid_ds *user_ds) {
    struct k_semid_ds ds;
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct semaphore_set *set =
        (struct semaphore_set *)find_allowed(&semaphore_sets, id, R_OK, &err);
    if (set) {
        ds = (struct k_semid_ds){.sem_perm = set->object.perm,
                                 .sem_otime = set->operation_time,
                                 .sem_ctime = set->change_time,
                                 .sem_nsems = set->count};
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return err ? err : copy_to_user(user_ds, &ds, sizeof(ds));
}

static long change_semaphore_set(long id, const struct k_semid_ds *user_ds) {
    struct k_semid_ds ds;
    if (copy_from_user(&ds, user_ds, sizeof(ds)) != 0) {
        return -EFAULT;
    }
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct semaphore_set *set =
        (struct semaphore_set *)find_owned(&semaphore_sets, id, &err);
    if (set) {
        change_perm(&set->object.perm, &ds.sem_perm);
        set->change_time = get_seconds();
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return err;
}

static long remove_semaphore_set(long id) {
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct semaphore_set *set =
        (struct semaphore_set *)find_owned(&semaphore_sets, id, &err);
    if (set) {
        remove_object(&semaphore_sets, &set->object);
        waitq_wakeup_all(&set->waiters);
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (set) {
        free_undos(set->undos);
        kfree(set);
    }
    return err;
}

static long get_semaphore(long id, long index, long command) {
    int err = 0;
    struct semaphore semaphore = {0};
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct semaphore_set *set =
        (struct semaphore_set *)find_allowed(&semaphore_sets, id, R_OK, &err);
    if (set && (index < 0 || index >= set->count)) {
        err = -EINVAL;
    } else if (set) {
        semaphore = set->semaphores[index];
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);

    if (err) {
        return err;
    }
    switch (command) {
    case GETVAL:
        return semaphore.value;
    case GETPID:
        return semaphore.last_pid;
    case GETNCNT:
        return semaphore.grow_waiter_count;
    default:
        return semaphore.zero_waiter_count;
    }
}

static long set_semaphore(long id, long index, int value) {
    int err = 0;
    struct undo *undos = nullptr;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct semaphore_set *set =
        (struct semaphore_set *)find_allowed(&semaphore_sets, id, W_OK, &err);
    if (set && (index < 0 || index >= set->count)) {
        err = -EINVAL;
    } else if (set && (value < 0 || value > SEMVMX)) {
        err = -ERANGE;
    } else if (set) {
        set->semaphores[index].value = value;
        set->semaphores[index].last_pid = curproc()->pid;
        set->change_time = get_seconds();
        undos = take_undos(set, index);
        waitq_wakeup_all(&set->waiters);
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    free_undos(undos);
    return err;
}

static long get_all_semaphores(long id, uint16_t *user_values) {
    uint16_t *values = kmalloc(sizeof(*values) * SEMMSL);
    if (!values) {
        return -ENOMEM;
    }

    int err = 0;
    int count = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct semaphore_set *set =
        (struct semaphore_set *)find_allowed(&semaphore_sets, id, R_OK, &err);
    if (set) {
        count = set->count;
        for (int i = 0; i < count; i++) {
            values[i] = set->semaphores[i].value;
        }
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);

    if (!err) {
        err =
            copy_to_user(user_values, values, (size_t)count * sizeof(*values));
    }
    kfree(values);
    return err;
}

static int count_semaphores(long id) {
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct semaphore_set *set =
        (struct semaphore_set *)find_object(&semaphore_sets, id);
    int count = set ? set->count : 0;
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return count;
}

static bool are_values_good(const uint16_t *values, int count) {
    for (int i = 0; i < count; i++) {
        if (values[i] > SEMVMX) {
            return false;
        }
    }
    return true;
}

static long set_all_semaphores(long id, const uint16_t *user_values) {
    // Copy in as many as the set has
    uint16_t *values = kmalloc(SEMMSL * sizeof(*values));
    if (!values) {
        return -ENOMEM;
    }
    int count = count_semaphores(id);
    if (copy_from_user(values, user_values, (size_t)count * sizeof(*values)) !=
        0) {
        kfree(values);
        return -EFAULT;
    }

    // Set them all, or none. An id is one set's only, so the count is still
    // right
    int err = 0;
    struct undo *undos = nullptr;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct semaphore_set *set =
        (struct semaphore_set *)find_allowed(&semaphore_sets, id, W_OK, &err);
    if (set && !are_values_good(values, count)) {
        err = -ERANGE;
    } else if (set) {
        for (int i = 0; i < count; i++) {
            set->semaphores[i].value = values[i];
            set->semaphores[i].last_pid = curproc()->pid;
        }
        set->change_time = get_seconds();
        undos = take_undos(set, ALL_SEMAPHORES);
        waitq_wakeup_all(&set->waiters);
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    free_undos(undos);
    kfree(values);
    return err;
}

long sys_semctl(long id, long index, long command, long arg) {
    switch (command) {
    case IPC_STAT:
        return stat_semaphore_set(id, (struct k_semid_ds *)arg);
    case IPC_SET:
        return change_semaphore_set(id, (const struct k_semid_ds *)arg);
    case IPC_RMID:
        return remove_semaphore_set(id);
    case GETVAL:
    case GETPID:
    case GETNCNT:
    case GETZCNT:
        return get_semaphore(id, index, command);
    case SETVAL:
        return set_semaphore(id, index, (int)arg);
    case GETALL:
        return get_all_semaphores(id, (uint16_t *)arg);
    case SETALL:
        return set_all_semaphores(id, (const uint16_t *)arg);
    default:
        return -EINVAL;
    }
}

static int limit_value(int value) {
    if (value < 0) {
        return 0;
    }
    return value > SEMVMX ? SEMVMX : value;
}

static void undo_operations(struct semaphore_set *set, const struct proc *proc,
                            struct undo **taken) {
    bool is_changed = false;
    struct undo **link = &set->undos;
    while (*link) {
        // Skip those of others
        struct undo *undo = *link;
        if (undo->proc != proc) {
            link = &undo->next;
            continue;
        }

        // Undo this one, and take it off the list
        struct semaphore *semaphore = &set->semaphores[undo->index];
        semaphore->value = limit_value(semaphore->value + undo->amount);
        semaphore->last_pid = proc->pid;
        is_changed = true;
        *link = undo->next;
        undo->next = *taken;
        *taken = undo;
    }
    if (is_changed) {
        set->operation_time = get_seconds();
        waitq_wakeup_all(&set->waiters);
    }
}

void ipc_exit(struct proc *proc) {
    // Undo what it did to each set
    struct undo *undos = nullptr;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        struct semaphore_set *set =
            (struct semaphore_set *)semaphore_sets.objects[slot];
        if (set) {
            undo_operations(set, proc, &undos);
        }
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    free_undos(undos);

    // Free the removed segments that it was the last to have
    free_unused_segments();
}

/*
 * Message queues
 */

struct message {
    struct message *next;
    long type;
    size_t size;
    char text[];
};

struct message_queue {
    struct ipc_object object;
    struct message *first, *last;
    uint64_t message_count, byte_count, max_bytes;
    int32_t last_sender_pid, last_receiver_pid;
    int64_t send_time, receive_time, change_time;
    struct waitq receivers, senders;
};

static struct ipc_table message_queues;

static struct message_queue *create_queue(void) {
    struct message_queue *queue = allocate_zeroed(sizeof(*queue));
    if (queue) {
        queue->max_bytes = MSGMNB;
        queue->change_time = get_seconds();
        waitq_init(&queue->receivers);
        waitq_init(&queue->senders);
    }
    return queue;
}

long sys_msgget(int32_t key, long flags) {
    // Make a new one, in case there is none
    struct message_queue *new_queue = create_queue();
    if (!new_queue) {
        return -ENOMEM;
    }

    // Look for the key; if need be, add the new one
    struct ipc_object *found;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    long result = look_up(&message_queues, key, flags, &found);
    if (result == 0 && found) {
        result = found->id;
    } else if (result == 0) {
        result = add_object(&message_queues, &new_queue->object, key, flags);
        if (result >= 0) {
            new_queue = nullptr;
        }
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);

    // Free it, if it was not used
    kfree(new_queue);
    return result;
}

// Copy in a message, struct { long type; char text[size]; } for the user.
static int read_message(const void *user_message, size_t size,
                        struct message **message) {
    *message = kmalloc(sizeof(**message) + size);
    if (!*message) {
        return -ENOMEM;
    }
    (*message)->next = nullptr;
    (*message)->size = size;
    const char *user_text = (const char *)user_message + sizeof(*message)->type;

    int err = 0;
    if (copy_from_user(&(*message)->type, user_message,
                       sizeof(*message)->type) != 0 ||
        copy_from_user((*message)->text, user_text, size) != 0) {
        err = -EFAULT;
    } else if ((*message)->type < 1) {
        err = -EINVAL;
    }
    if (err) {
        kfree(*message);
    }
    return err;
}

static bool has_room(const struct message_queue *queue, size_t size) {
    return queue->byte_count + size <= queue->max_bytes &&
           queue->message_count < queue->max_bytes;
}

static void append_message(struct message_queue *queue,
                           struct message *message) {
    if (queue->last) {
        queue->last->next = message;
    } else {
        queue->first = message;
    }
    queue->last = message;
    queue->message_count++;
    queue->byte_count += message->size;
    queue->last_sender_pid = curproc()->pid;
    queue->send_time = get_seconds();
    waitq_wakeup_all(&queue->receivers);
}

static int send_message_locked(long id, struct message *message, long flags) {
    int err = 0;
    struct message_queue *queue =
        (struct message_queue *)find_allowed(&message_queues, id, W_OK, &err);
    while (queue && !has_room(queue, message->size)) {
        if (flags & IPC_NOWAIT) {
            return -EAGAIN;
        }
        err = wait_on(&queue->senders, 0);
        if (err) {
            return err;
        }
        queue =
            (struct message_queue *)find_again(&message_queues, id, W_OK, &err);
    }
    if (queue) {
        append_message(queue, message);
    }
    return err;
}

long sys_msgsnd(long id, const void *user_message, size_t size, long flags) {
    // Copy the message in
    if (size > MSGMAX) {
        return -EINVAL;
    }
    struct message *message;
    int err = read_message(user_message, size, &message);
    if (err) {
        return err;
    }

    // Queue it
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    err = send_message_locked(id, message, flags);
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (err) {
        kfree(message);
    }
    return err;
}

// Find the message msgrcv wants: the first; the first of a type, or of any
// other (MSG_EXCEPT); or the lowest type up to -type, the first of those.
// Returns the pointer that points to it.
static struct message **choose_message(struct message_queue *queue, long type,
                                       long flags) {
    struct message **lowest = nullptr;
    for (struct message **link = &queue->first; *link; link = &(*link)->next) {
        long this_type = (*link)->type;
        if (type == 0) {
            return link;
        }
        if (type > 0) {
            bool is_wanted =
                flags & MSG_EXCEPT ? this_type != type : this_type == type;
            if (is_wanted) {
                return link;
            }
        } else if (this_type + type <= 0 &&
                   (!lowest || this_type < (*lowest)->type)) {
            lowest = link;
        }
    }
    return lowest;
}

static struct message *take_message(struct message_queue *queue,
                                    struct message **link) {
    // Take it off the list; if it was the last, find the new last
    struct message *message = *link;
    *link = message->next;
    if (queue->last == message) {
        queue->last = queue->first;
        while (queue->last && queue->last->next) {
            queue->last = queue->last->next;
        }
    }

    // Count it out; now there may be room
    queue->message_count--;
    queue->byte_count -= message->size;
    queue->last_receiver_pid = curproc()->pid;
    queue->receive_time = get_seconds();
    waitq_wakeup_all(&queue->senders);
    return message;
}

static int receive_message_locked(long id, size_t size, long type, long flags,
                                  struct message **message) {
    int err = 0;
    struct message_queue *queue =
        (struct message_queue *)find_allowed(&message_queues, id, R_OK, &err);
    while (queue) {
        // Take the message, if there is one
        struct message **link = choose_message(queue, type, flags);
        if (link) {
            if ((*link)->size > size && !(flags & MSG_NOERROR)) {
                return -E2BIG; // it stays, for another try
            }
            *message = take_message(queue, link);
            return 0;
        }

        // None: sleep, then look again
        if (flags & IPC_NOWAIT) {
            return -ENOMSG;
        }
        err = wait_on(&queue->receivers, 0);
        if (err) {
            return err;
        }
        queue =
            (struct message_queue *)find_again(&message_queues, id, R_OK, &err);
    }
    return err;
}

long sys_msgrcv(long id, void *user_message, size_t size, long type,
                long flags) {
    // Take a message off the queue
    if (size > INT64_MAX) {
        return -EINVAL;
    }
    struct message *message;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    int err = receive_message_locked(id, size, type, flags, &message);
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (err) {
        return err;
    }

    // Copy it out. If that fails the message is lost, as on Linux
    size_t len = message->size < size ? message->size : size;
    char *user_text = (char *)user_message + sizeof(message->type);
    if (copy_to_user(user_message, &message->type, sizeof(message->type)) !=
            0 ||
        copy_to_user(user_text, message->text, len) != 0) {
        err = -EFAULT;
    }
    kfree(message);
    return err ? err : (long)len;
}

static long stat_queue(long id, struct k_msqid_ds *user_ds) {
    struct k_msqid_ds ds;
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct message_queue *queue =
        (struct message_queue *)find_allowed(&message_queues, id, R_OK, &err);
    if (queue) {
        ds = (struct k_msqid_ds){.msg_perm = queue->object.perm,
                                 .msg_stime = queue->send_time,
                                 .msg_rtime = queue->receive_time,
                                 .msg_ctime = queue->change_time,
                                 .msg_cbytes = queue->byte_count,
                                 .msg_qnum = queue->message_count,
                                 .msg_qbytes = queue->max_bytes,
                                 .msg_lspid = queue->last_sender_pid,
                                 .msg_lrpid = queue->last_receiver_pid};
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return err ? err : copy_to_user(user_ds, &ds, sizeof(ds));
}

static long change_queue(long id, const struct k_msqid_ds *user_ds) {
    struct k_msqid_ds ds;
    if (copy_from_user(&ds, user_ds, sizeof(ds)) != 0) {
        return -EFAULT;
    }
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct message_queue *queue =
        (struct message_queue *)find_owned(&message_queues, id, &err);
    if (queue && ds.msg_qbytes > MSGMNB && curproc()->cred.euid != 0) {
        err = -EPERM; // only root may make it larger than that
    } else if (queue) {
        change_perm(&queue->object.perm, &ds.msg_perm);
        queue->max_bytes = ds.msg_qbytes;
        queue->change_time = get_seconds();
        waitq_wakeup_all(&queue->senders); // there may be room now
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    return err;
}

static void free_queue(struct message_queue *queue) {
    struct message *message = queue->first;
    while (message) {
        struct message *next = message->next;
        kfree(message);
        message = next;
    }
    kfree(queue);
}

static long remove_queue(long id) {
    int err = 0;
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    struct message_queue *queue =
        (struct message_queue *)find_owned(&message_queues, id, &err);
    if (queue) {
        remove_object(&message_queues, &queue->object);
        waitq_wakeup_all(
            &queue->receivers); // they look for it, and find it gone
        waitq_wakeup_all(&queue->senders);
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
    if (queue) {
        free_queue(queue);
    }
    return err;
}

long sys_msgctl(long id, long command, void *user_ds) {
    switch (command) {
    case IPC_STAT:
        return stat_queue(id, user_ds);
    case IPC_SET:
        return change_queue(id, user_ds);
    case IPC_RMID:
        return remove_queue(id);
    default:
        return -EINVAL;
    }
}

/*
 * /proc/sysvipc
 */

static void report_object(struct kbuf *buf, const struct ipc_object *object) {
    const struct k_ipc_perm *perm = &object->perm;
    kbuf_printf(buf, "%d %d %u %u %u %u %u", perm->key, object->id, perm->mode,
                perm->uid, perm->gid, perm->cuid, perm->cgid);
}

void ipc_report_segments(struct kbuf *buf) {
    free_unused_segments();
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        const struct segment *segment =
            (struct segment *)segments.objects[slot];
        if (segment) {
            report_object(buf, &segment->object);
            kbuf_printf(buf, " %lu %d %d %d %ld %ld %ld\n", segment->size,
                        vobj_count_attachments(segment->memory),
                        segment->creator_pid, segment->last_pid,
                        segment->attach_time, segment->detach_time,
                        segment->change_time);
        }
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
}

void ipc_report_semaphores(struct kbuf *buf) {
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        const struct semaphore_set *set =
            (struct semaphore_set *)semaphore_sets.objects[slot];
        if (set) {
            report_object(buf, &set->object);
            kbuf_printf(buf, " %d %ld %ld\n", set->count, set->operation_time,
                        set->change_time);
        }
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
}

void ipc_report_messages(struct kbuf *buf) {
    uint64_t irq_flags = spin_lock_irqsave(&sched_lock);
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        const struct message_queue *queue =
            (struct message_queue *)message_queues.objects[slot];
        if (queue) {
            report_object(buf, &queue->object);
            kbuf_printf(buf, " %lu %lu %lu %d %d %ld %ld %ld\n",
                        queue->byte_count, queue->message_count,
                        queue->max_bytes, queue->last_sender_pid,
                        queue->last_receiver_pid, queue->send_time,
                        queue->receive_time, queue->change_time);
        }
    }
    spin_unlock_irqrestore(&sched_lock, irq_flags);
}
