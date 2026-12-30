#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_size_t
#define __NEED_pid_t
#define __NEED_time_t
#include <bits/alltypes.h>

#include <sys/ipc.h>

struct semid_ds {
    struct ipc_perm sem_perm;
    time_t sem_otime;
    long __reserved1;
    time_t sem_ctime;
    long __reserved2;
    unsigned short sem_nsems;
    char __nsems_pad[sizeof(long) - sizeof(short)];
    long __reserved3[2];
};

struct sembuf {
    unsigned short sem_num;
    short sem_op;
    short sem_flg;
};

#define SEM_UNDO 0x1000
#define GETPID   11
#define GETVAL   12
#define GETALL   13
#define GETNCNT  14
#define GETZCNT  15
#define SETVAL   16
#define SETALL   17

struct timespec;

int semctl(int id, int index, int command, ...);
int semget(key_t key, int count, int flags);
int semop(int id, struct sembuf *operations, size_t count);
int semtimedop(int id, struct sembuf *operations, size_t count,
               const struct timespec *timeout);

#ifdef __cplusplus
}
#endif
