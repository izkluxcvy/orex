#include <stdarg.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/stat.h>
#include <time.h>

#include "pthread_impl.h"
#include "syscall.h"

key_t ftok(const char *path, int id) {
    struct stat status;
    if (stat(path, &status) != 0) {
        return -1;
    }
    unsigned inode = status.st_ino & 0xffff;
    unsigned device = status.st_dev & 0xff;
    unsigned number = id & 0xff;
    return (key_t)(number << 24 | device << 16 | inode);
}

int shmget(key_t key, size_t size, int flags) {
    constexpr size_t too_large = (size_t)1 << 62;
    if (size > too_large) {
        size = too_large;
    }
    return __check_syscall(__syscall3(SYS_shmget, key, size, flags));
}

void *shmat(int id, const void *addr, int flags) {
    return (void *)__check_syscall(
        __syscall3(SYS_shmat, id, (long)addr, flags));
}

int shmdt(const void *addr) {
    return __check_syscall(__syscall1(SYS_shmdt, (long)addr));
}

int shmctl(int id, int command, struct shmid_ds *status) {
    return __check_syscall(__syscall3(SYS_shmctl, id, command, (long)status));
}

int semget(key_t key, int count, int flags) {
    return __check_syscall(__syscall3(SYS_semget, key, count, flags));
}

int semop(int id, struct sembuf *operations, size_t count) {
    return semtimedop(id, operations, count, nullptr);
}

int semtimedop(int id, struct sembuf *operations, size_t count,
               const struct timespec *timeout) {
    return __check_syscall(
        __syscall4(SYS_semtimedop, id, (long)operations, count, (long)timeout));
}

int semctl(int id, int index, int command, ...) {
    long arg = 0;
    va_list args;
    va_start(args, command);
    switch (command) {
    case SETVAL:
        arg = va_arg(args, int);
        break;
    case GETALL:
    case SETALL:
    case IPC_STAT:
    case IPC_SET:
        arg = (long)va_arg(args, void *);
        break;
    }
    va_end(args);
    return __check_syscall(__syscall4(SYS_semctl, id, index, command, arg));
}

int msgget(key_t key, int flags) {
    return __check_syscall(__syscall2(SYS_msgget, key, flags));
}

int msgsnd(int id, const void *message, size_t size, int flags) {
    return __check_syscall(
        __syscall_cp4(SYS_msgsnd, id, (long)message, size, flags));
}

ssize_t msgrcv(int id, void *message, size_t size, long type, int flags) {
    return __check_syscall(
        __syscall_cp5(SYS_msgrcv, id, (long)message, size, type, flags));
}

int msgctl(int id, int command, struct msqid_ds *status) {
    return __check_syscall(__syscall3(SYS_msgctl, id, command, (long)status));
}
