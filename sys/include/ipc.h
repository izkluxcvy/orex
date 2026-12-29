#pragma once

#include <stddef.h>
#include <stdint.h>

struct k_timespec;
struct kbuf;
struct proc;

#define IPC_PRIVATE 0
#define IPC_CREAT   01000
#define IPC_EXCL    02000
#define IPC_NOWAIT  04000
#define IPC_RMID    0
#define IPC_SET     1
#define IPC_STAT    2

struct k_ipc_perm {
    int32_t key;
    uint32_t uid, gid, cuid, cgid;
    uint32_t mode;
    uint16_t seq, pad;
    uint64_t unused[2];
};

struct k_shmid_ds {
    struct k_ipc_perm shm_perm;
    uint64_t shm_segsz;
    int64_t shm_atime, shm_dtime, shm_ctime;
    int32_t shm_cpid, shm_lpid;
    uint64_t shm_nattch;
    uint64_t unused[2];
};

struct k_semid_ds {
    struct k_ipc_perm sem_perm;
    int64_t sem_otime;
    uint64_t unused1;
    int64_t sem_ctime;
    uint64_t unused2;
    uint64_t sem_nsems;
    uint64_t unused[2];
};

struct k_msqid_ds {
    struct k_ipc_perm msg_perm;
    int64_t msg_stime, msg_rtime, msg_ctime;
    uint64_t msg_cbytes, msg_qnum, msg_qbytes;
    int32_t msg_lspid, msg_lrpid;
    uint64_t unused[2];
};

long sys_shmget(int32_t key, size_t size, long flags);
long sys_shmat(long id, uintptr_t addr, long flags);
long sys_shmdt(uintptr_t addr);
long sys_shmctl(long id, long command, void *user_ds);
long sys_semget(int32_t key, long count, long flags);
long sys_semtimedop(long id, const void *user_operations, long count,
                    const struct k_timespec *user_timeout);
long sys_semctl(long id, long index, long command, long arg);
long sys_msgget(int32_t key, long flags);
long sys_msgsnd(long id, const void *user_message, size_t size, long flags);
long sys_msgrcv(long id, void *user_message, size_t size, long type,
                long flags);
long sys_msgctl(long id, long command, void *user_ds);

void ipc_exit(struct proc *proc);

void ipc_report_segments(struct kbuf *buf);
void ipc_report_semaphores(struct kbuf *buf);
void ipc_report_messages(struct kbuf *buf);

long sys_mq_open(const char *user_name, long flags, long mode,
                 const void *user_attr);
long sys_mq_unlink(const char *user_name);
long sys_mq_timedsend(long fd, const void *user_data, size_t len,
                      unsigned long priority,
                      const struct k_timespec *user_time);
long sys_mq_timedreceive(long fd, void *user_data, size_t size,
                         unsigned *user_priority,
                         const struct k_timespec *user_time);
long sys_mq_notify(long fd, const void *user_event);
long sys_mq_getsetattr(long fd, const void *user_new, void *user_old);
