#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <utmpx.h>

#define UTMPX_FILE "/var/run/utmpx"

static int fd = -1;
static struct utmpx rec;

void setutxent() {
    if (fd >= 0) {
        lseek(fd, 0, SEEK_SET);
    }
}

void endutxent() {
    if (fd >= 0) {
        close(fd);
        fd = -1;
    }
}

static int opened() {
    if (fd < 0) {
        fd = open(UTMPX_FILE, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            fd = open(UTMPX_FILE, O_RDONLY | O_CLOEXEC);
        }
    }
    return fd >= 0;
}

struct utmpx *getutxent() {
    if (!opened() || read(fd, &rec, sizeof(rec)) != (ssize_t)sizeof(rec)) {
        return nullptr;
    }
    return &rec;
}

static int is_login(short t) {
    return t == INIT_PROCESS || t == LOGIN_PROCESS || t == USER_PROCESS ||
           t == DEAD_PROCESS;
}

struct utmpx *getutxid(const struct utmpx *id) {
    for (struct utmpx *u; (u = getutxent());) {
        if (is_login(id->ut_type)
                ? is_login(u->ut_type) &&
                      !strncmp(u->ut_id, id->ut_id, sizeof(u->ut_id))
                : u->ut_type == id->ut_type) {
            return u;
        }
    }
    return nullptr;
}

struct utmpx *getutxline(const struct utmpx *line) {
    for (struct utmpx *u; (u = getutxent());) {
        if ((u->ut_type == LOGIN_PROCESS || u->ut_type == USER_PROCESS) &&
            !strncmp(u->ut_line, line->ut_line, sizeof(u->ut_line))) {
            return u;
        }
    }
    return nullptr;
}

struct utmpx *pututxline(const struct utmpx *u) {
    struct utmpx copy = *u;
    setutxent();
    off_t at =
        getutxid(&copy) ? lseek(fd, 0, SEEK_CUR) - (off_t)sizeof(rec) : -1;
    if (fd < 0) {
        errno = ENOENT;
        return nullptr;
    }
    if (at < 0) {
        at = lseek(fd, 0, SEEK_END);
    }
    if (pwrite(fd, &copy, sizeof(copy), at) != (ssize_t)sizeof(copy)) {
        return nullptr;
    }
    rec = copy;
    return &rec;
}
