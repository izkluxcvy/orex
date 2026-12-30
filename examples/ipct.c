#include <err.h>
#include <fcntl.h>
#include <mqueue.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <sys/wait.h>
#include <unistd.h>

#define SEGMENT_SIZE 4096

struct note {
    long type;
    char text[32];
};

struct ids {
    int segment, semaphore, queue;
};

static struct ids create_objects(void) {
    struct ids ids = {
        .segment = shmget(IPC_PRIVATE, SEGMENT_SIZE, IPC_CREAT | 0600),
        .semaphore = semget(IPC_PRIVATE, 1, IPC_CREAT | 0600),
        .queue = msgget(IPC_PRIVATE, IPC_CREAT | 0600),
    };
    if (ids.segment < 0 || ids.semaphore < 0 || ids.queue < 0) {
        err(1, "create_objects");
    }
    semctl(ids.semaphore, 0, SETVAL, 0);
    return ids;
}

static void remove_objects(const struct ids *ids) {
    shmctl(ids->segment, IPC_RMID, nullptr);
    semctl(ids->semaphore, 0, IPC_RMID);
    msgctl(ids->queue, IPC_RMID, nullptr);
}

static void change_semaphore(int semaphore, int change) {
    struct sembuf operation = {.sem_num = 0, .sem_op = change};
    semop(semaphore, &operation, 1);
}

static void run_child(const struct ids *ids) {

    char *memory = shmat(ids->segment, nullptr, 0);
    strcpy(memory, "written by the child");
    change_semaphore(ids->semaphore, 1);

    struct note second = {2, "second type"};
    struct note first = {1, "first type"};
    msgsnd(ids->queue, &second, sizeof second.text, 0);
    msgsnd(ids->queue, &first, sizeof first.text, 0);
}

static void run_parent(const struct ids *ids) {

    const char *memory = shmat(ids->segment, nullptr, 0);
    change_semaphore(ids->semaphore, -1);
    printf("shared memory: %s\n", memory);

    struct note note;
    msgrcv(ids->queue, &note, sizeof note.text, 1, 0);
    printf("message of type %ld: %s\n", note.type, note.text);
    msgrcv(ids->queue, &note, sizeof note.text, 0, 0);
    printf("then type %ld: %s\n", note.type, note.text);

    wait(nullptr);
    struct shmid_ds status;
    shmctl(ids->segment, IPC_STAT, &status);
    printf("attached %d time(s), %zu bytes\n", (int)status.shm_nattch,
           status.shm_segsz);
}

static void run_ipcs(void) {
    fflush(stdout);
    if (fork() == 0) {
        execlp("ipcs", "ipcs", (char *)nullptr);
        _exit(127);
    }
    wait(nullptr);
}

static void try_system_v(void) {
    struct ids ids = create_objects();
    if (fork() == 0) {
        run_child(&ids);
        _exit(0);
    }
    run_parent(&ids);
    run_ipcs();
    remove_objects(&ids);
}

static volatile sig_atomic_t is_notified;

static void note_signal(int) { is_notified = 1; }

static void receive_message(mqd_t queue, const char *label) {
    char text[32];
    unsigned priority;
    mq_receive(queue, text, sizeof text, &priority);
    printf("%s: %s (priority %u)\n", label, text, priority);
}

static void try_posix(void) {

    struct mq_attr attr = {.mq_maxmsg = 4, .mq_msgsize = 32};
    mqd_t queue = mq_open("/demo", O_CREAT | O_RDWR, 0600, &attr);
    if (queue < 0) {
        err(1, "mq_open");
    }
    signal(SIGUSR1, note_signal);
    struct sigevent event = {.sigev_notify = SIGEV_SIGNAL,
                             .sigev_signo = SIGUSR1};
    mq_notify(queue, &event);

    mq_send(queue, "low", sizeof "low", 1);
    mq_send(queue, "high", sizeof "high", 9);
    printf("notified: %s\n", is_notified ? "yes" : "no");
    receive_message(queue, "first out");
    receive_message(queue, "then");
    mq_close(queue);
    mq_unlink("/demo");
}

int main(void) {
    try_system_v();
    try_posix();
    return 0;
}
