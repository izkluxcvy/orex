#include <errno.h>
#include <fcntl.h>
#include <shadow.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dbfile.h>

#define SHADOW "/etc/shadow"
#define LOCK   "/etc/.pwd.lock"

static long number(const char *s, int *bad) {
    if (!*s) {
        return -1;
    }
    char *end;
    long v = strtol(s, &end, 10);
    *bad |= *end != '\0';
    return v;
}

static int parse(char *line, struct spwd *sp) {
    char *f[9];
    int n = __db_fields(line, f, 9);
    int bad = 0;
    if (n < 2 || !*f[0]) {
        return -1;
    }
    for (int i = n; i < 9; i++) {
        f[i] = "";
    }
    sp->sp_namp = f[0];
    sp->sp_pwdp = f[1];
    sp->sp_lstchg = number(f[2], &bad);
    sp->sp_min = number(f[3], &bad);
    sp->sp_max = number(f[4], &bad);
    sp->sp_warn = number(f[5], &bad);
    sp->sp_inact = number(f[6], &bad);
    sp->sp_expire = number(f[7], &bad);
    sp->sp_flag = (unsigned long)number(f[8], &bad);
    return bad ? -1 : 0;
}

static int copy_out(const struct spwd *src, struct spwd *sp, char *buf,
                    size_t size) {
    *sp = *src;
    return (sp->sp_namp = __db_copy(src->sp_namp, &buf, &size)) &&
                   (sp->sp_pwdp = __db_copy(src->sp_pwdp, &buf, &size))
               ? 0
               : ERANGE;
}

int getspnam_r(const char *name, struct spwd *sp, char *buf, size_t size,
               struct spwd **result) {
    *result = nullptr;
    int err = 0;
    FILE *f = fopen(SHADOW, "re");
    if (!f) {
        return errno == ENOENT ? 0 : errno;
    }
    char *line = nullptr;
    size_t cap = 0;
    struct spwd tmp;
    while (__db_line(f, &line, &cap) == 0) {
        if (parse(line, &tmp) == 0 && !strcmp(tmp.sp_namp, name)) {
            if ((err = copy_out(&tmp, sp, buf, size)) == 0) {
                *result = sp;
            }
            break;
        }
    }
    free(line);
    fclose(f);
    return err;
}

static struct spwd one;
static char *one_line;
static size_t one_cap;

struct spwd *getspnam(const char *name) {
    FILE *f = fopen(SHADOW, "re");
    if (!f) {
        return nullptr;
    }
    struct spwd *r = nullptr;
    while (__db_line(f, &one_line, &one_cap) == 0) {
        if (parse(one_line, &one) == 0 && !strcmp(one.sp_namp, name)) {
            r = &one;
            break;
        }
    }
    fclose(f);
    if (!r) {
        errno = ENOENT;
    }
    return r;
}

struct spwd *fgetspent(FILE *f) {
    while (__db_line(f, &one_line, &one_cap) == 0) {
        if (parse(one_line, &one) == 0) {
            return &one;
        }
    }
    return nullptr;
}

struct spwd *sgetspent(const char *s) {
    size_t n = strlen(s) + 1;
    if (n > one_cap) {
        char *grow = realloc(one_line, n);
        if (!grow) {
            return nullptr;
        }
        one_line = grow;
        one_cap = n;
    }
    memcpy(one_line, s, n);
    one_line[strcspn(one_line, "\n")] = '\0';
    return parse(one_line, &one) == 0 ? &one : nullptr;
}

static FILE *ent;

void setspent() {
    if (ent) {
        rewind(ent);
    }
}

void endspent() {
    if (ent) {
        fclose(ent);
        ent = nullptr;
    }
}

struct spwd *getspent() {
    if (!ent && !(ent = fopen(SHADOW, "re"))) {
        return nullptr;
    }
    return fgetspent(ent);
}

static void put_num(FILE *f, long v, int last) {
    if (v >= 0) {
        fprintf(f, "%ld", v);
    }
    if (!last) {
        fputc(':', f);
    }
}

int putspent(const struct spwd *sp, FILE *f) {
    fprintf(f, "%s:%s:", sp->sp_namp, sp->sp_pwdp ? sp->sp_pwdp : "");
    put_num(f, sp->sp_lstchg, 0);
    put_num(f, sp->sp_min, 0);
    put_num(f, sp->sp_max, 0);
    put_num(f, sp->sp_warn, 0);
    put_num(f, sp->sp_inact, 0);
    put_num(f, sp->sp_expire, 0);
    if (sp->sp_flag != (unsigned long)-1) {
        fprintf(f, "%lu", sp->sp_flag);
    }
    fputc('\n', f);
    return ferror(f) ? -1 : 0;
}

static int lock_fd = -1;

int lckpwdf() {
    if (lock_fd >= 0) {
        return 0;
    }
    int fd = open(LOCK, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) {
        return errno == EROFS ? 0 : -1;
    }
    struct flock fl = {.l_type = F_WRLCK, .l_whence = SEEK_SET};
    for (int i = 0; i < 15; i++) {
        if (fcntl(fd, F_SETLK, &fl) == 0) {
            lock_fd = fd;
            return 0;
        }
        sleep(1);
    }
    close(fd);
    return -1;
}

int ulckpwdf() {
    if (lock_fd < 0) {
        return -1;
    }
    close(lock_fd);
    lock_fd = -1;
    return 0;
}
