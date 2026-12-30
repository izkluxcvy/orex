#include <err.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include <unistd.h>

struct kind {
    char id_option, key_option;
    int (*find)(key_t key);
    int (*remove)(int id);
};

static int find_queue(key_t key) { return msgget(key, 0); }
static int find_set(key_t key) { return semget(key, 0, 0); }
static int find_segment(key_t key) { return shmget(key, 0, 0); }

static int remove_queue(int id) { return msgctl(id, IPC_RMID, nullptr); }
static int remove_set(int id) { return semctl(id, 0, IPC_RMID); }
static int remove_segment(int id) { return shmctl(id, IPC_RMID, nullptr); }

static const struct kind kinds[] = {
    {'q', 'Q', find_queue, remove_queue},
    {'s', 'S', find_set, remove_set},
    {'m', 'M', find_segment, remove_segment},
};

[[noreturn]] static void exit_with_usage(void) {
    fprintf(stderr, "usage: ipcrm [-q msgid | -Q msgkey | -s semid | -S semkey "
                    "| -m shmid | "
                    "-M shmkey]...\n");
    exit(1);
}

static long read_number(const char *text, long min, long max) {
    char *end;
    errno = 0;
    long number = strtol(text, &end, 0);
    if (end == text || *end || errno || number < min || number > max) {
        errx(1, "%s: bad number", text);
    }
    return number;
}

static key_t read_key(const char *text) {
    key_t key = (key_t)read_number(text, INT_MIN, UINT_MAX);
    if (key == IPC_PRIVATE) {
        errx(1, "%s: finds nothing", text);
    }
    return key;
}

static bool remove_object(const struct kind *kind, int option,
                          const char *text) {
    int id;
    if (option == kind->id_option) {
        id = read_number(text, 0, INT_MAX);
    } else {
        id = kind->find(read_key(text));
    }
    if (id < 0 || kind->remove(id) != 0) {
        warn("-%c %s", option, text);
        return false;
    }
    return true;
}

static const struct kind *find_kind(int option) {
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        if (option == kinds[i].id_option || option == kinds[i].key_option) {
            return &kinds[i];
        }
    }
    exit_with_usage();
}

int main(int argc, char **argv) {
    int status = 0;
    int option;
    if (argc < 2) {
        exit_with_usage();
    }
    while ((option = getopt(argc, argv, "q:Q:s:S:m:M:")) != -1) {
        if (!remove_object(find_kind(option), option, optarg)) {
            status = 1;
        }
    }
    if (optind < argc) {
        exit_with_usage();
    }
    return status;
}
