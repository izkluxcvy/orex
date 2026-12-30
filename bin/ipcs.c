#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

enum {
    FIELD_KEY,
    FIELD_ID,
    FIELD_MODE,
    FIELD_UID,
    FIELD_GID,
    FIELD_CREATOR_UID,
    FIELD_CREATOR_GID,
    COMMON_FIELD_COUNT,
    MAX_FIELD_COUNT = 16,
};

struct column {
    char option;
    const char *title;
    int width;
    int field;
};

struct kind {
    char letter;
    const char *title;
    const char *facility;
    const char *path;
    char write_letter;
    struct column columns[9];
};

static const struct kind kinds[] = {
    {'q',
     "Message Queues:",
     "Message Queues",
     "/proc/sysvipc/msg",
     'w',
     {{'o', "CBYTES", 6, 0},
      {'o', "QNUM", 5, 1},
      {'b', "QBYTES", 6, 2},
      {'p', "LSPID", 5, 3},
      {'p', "LRPID", 5, 4},
      {'t', "STIME", 8, 5},
      {'t', "RTIME", 8, 6},
      {'t', "CTIME", 8, 7}}},
    {'m',
     "Shared Memory:",
     "Shared Memory",
     "/proc/sysvipc/shm",
     'w',
     {{'o', "NATTCH", 6, 1},
      {'b', "SEGSZ", 8, 0},
      {'p', "CPID", 5, 2},
      {'p', "LPID", 5, 3},
      {'t', "ATIME", 8, 4},
      {'t', "DTIME", 8, 5},
      {'t', "CTIME", 8, 6}}},
    {'s',
     "Semaphores:",
     "Semaphores",
     "/proc/sysvipc/sem",
     'a',
     {{'b', "NSEMS", 5, 0}, {'t', "OTIME", 8, 1}, {'t', "CTIME", 8, 2}}},
};

#define KIND_COUNT (sizeof kinds / sizeof kinds[0])

static bool is_given[128];

[[noreturn]] static void exit_with_usage(void) {
    fprintf(stderr, "usage: ipcs [-qms] [-a | -bcopt]\n");
    exit(1);
}

static void print_owner(long uid, long gid) {
    const struct passwd *user = getpwuid(uid);
    const struct group *group = getgrgid(gid);
    if (user) {
        printf(" %-8s", user->pw_name);
    } else {
        printf(" %-8ld", uid);
    }
    if (group) {
        printf(" %-8s", group->gr_name);
    } else {
        printf(" %-8ld", gid);
    }
}

static void print_time(time_t time) {
    if (time == 0) {
        printf(" no-entry");
        return;
    }
    const struct tm *local = localtime(&time);
    printf(" %2d:%02d:%02d", local->tm_hour, local->tm_min, local->tm_sec);
}

static void print_mode(long mode, char write_letter) {
    printf(" --");
    for (int shift = 6; shift >= 0; shift -= 3) {
        long bits = mode >> shift;
        putchar(bits & 4 ? 'r' : '-');
        putchar(bits & 2 ? write_letter : '-');
        putchar('-');
    }
}

static void print_object(const struct kind *kind, const long *fields) {
    unsigned key = (unsigned)fields[FIELD_KEY];
    printf("%c %9ld 0x%08x", kind->letter, fields[FIELD_ID], key);
    print_mode(fields[FIELD_MODE], kind->write_letter);
    print_owner(fields[FIELD_UID], fields[FIELD_GID]);
    if (is_given['c']) {
        print_owner(fields[FIELD_CREATOR_UID], fields[FIELD_CREATOR_GID]);
    }
    for (const struct column *column = kind->columns; column->title; column++) {
        long value = fields[COMMON_FIELD_COUNT + column->field];
        if (!is_given[(int)column->option]) {
            continue;
        }
        if (column->option == 't') {
            print_time(value);
        } else {
            printf(" %*ld", column->width, value);
        }
    }
    putchar('\n');
}

static void print_titles(const struct kind *kind) {
    printf("%s\n", kind->title);
    printf("T %9s %10s %11s %-8s %-8s", "ID", "KEY", "MODE", "OWNER", "GROUP");
    if (is_given['c']) {
        printf(" %-8s %-8s", "CREATOR", "CGROUP");
    }
    for (const struct column *column = kind->columns; column->title; column++) {
        if (is_given[(int)column->option]) {
            printf(" %*s", column->width, column->title);
        }
    }
    putchar('\n');
}

static int read_fields(const char *line, long fields[MAX_FIELD_COUNT]) {
    int count = 0;
    while (count < MAX_FIELD_COUNT) {
        char *end;
        long value = strtol(line, &end, 10);
        if (end == line) {
            break;
        }
        fields[count++] = value;
        line = end;
    }
    return count;
}

static void list_kind(const struct kind *kind) {
    FILE *file = fopen(kind->path, "r");
    if (!file) {
        printf("%s facility not in system.\n", kind->facility);
        return;
    }
    print_titles(kind);
    char *line = nullptr;
    size_t size = 0;
    while (getline(&line, &size, file) != -1) {
        long fields[MAX_FIELD_COUNT] = {};
        if (read_fields(line, fields) >= COMMON_FIELD_COUNT) {
            print_object(kind, fields);
        }
    }
    free(line);
    fclose(file);
}

static void print_heading(void) {
    char date[64];
    time_t now = time(nullptr);
    strftime(date, sizeof date, "%a %b %e %H:%M:%S %Z %Y", localtime(&now));
    printf("IPC status from /proc/sysvipc as of %s\n", date);
}

int main(int argc, char **argv) {

    int option;
    while ((option = getopt(argc, argv, "qmsabcopt")) != -1) {
        if (option == '?') {
            exit_with_usage();
        }
        is_given[option] = true;
    }
    if (optind < argc) {
        exit_with_usage();
    }
    if (is_given['a']) {
        is_given['b'] = is_given['c'] = is_given['o'] = is_given['p'] =
            is_given['t'] = true;
    }

    print_heading();
    bool is_all = !is_given['q'] && !is_given['m'] && !is_given['s'];
    for (size_t i = 0; i < KIND_COUNT; i++) {
        if (is_all || is_given[(int)kinds[i].letter]) {
            list_kind(&kinds[i]);
        }
    }
    return fflush(stdout) == 0 ? 0 : 1;
}
