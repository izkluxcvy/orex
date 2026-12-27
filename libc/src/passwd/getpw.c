#include <errno.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>

#include <dbfile.h>

#define PASSWD "/etc/passwd"

static int parse(char *line, struct passwd *pw) {
    char *f[7];
    char *end;
    if (__db_fields(line, f, 7) != 7) {
        return -1;
    }
    pw->pw_name = f[0];
    pw->pw_passwd = f[1];
    pw->pw_uid = (uid_t)strtoul(f[2], &end, 10);
    if (*end || !*f[2]) {
        return -1;
    }
    pw->pw_gid = (gid_t)strtoul(f[3], &end, 10);
    if (*end || !*f[3]) {
        return -1;
    }
    pw->pw_gecos = f[4];
    pw->pw_dir = f[5];
    pw->pw_shell = f[6];
    return 0;
}

static int copy_out(const struct passwd *src, struct passwd *pw, char *buf,
                    size_t size) {
    *pw = *src;
    if (!(pw->pw_name = __db_copy(src->pw_name, &buf, &size)) ||
        !(pw->pw_passwd = __db_copy(src->pw_passwd, &buf, &size)) ||
        !(pw->pw_gecos = __db_copy(src->pw_gecos, &buf, &size)) ||
        !(pw->pw_dir = __db_copy(src->pw_dir, &buf, &size)) ||
        !(pw->pw_shell = __db_copy(src->pw_shell, &buf, &size))) {
        return ERANGE;
    }
    return 0;
}

static int search(int (*match)(const struct passwd *, const void *),
                  const void *key, struct passwd *pw, char *buf, size_t size,
                  struct passwd **result) {
    *result = nullptr;
    int saved = errno;
    FILE *f = fopen(PASSWD, "re");
    if (!f) {
        int err = errno == ENOENT ? 0 : errno;
        errno = saved;
        return err;
    }
    char *line = nullptr;
    size_t cap = 0;
    int err = 0;
    struct passwd tmp;
    while (__db_line(f, &line, &cap) == 0) {
        if (parse(line, &tmp) == 0 && match(&tmp, key)) {
            if ((err = copy_out(&tmp, pw, buf, size)) == 0) {
                *result = pw;
            }
            break;
        }
    }
    free(line);
    fclose(f);
    errno = saved;
    return err;
}

static int by_name(const struct passwd *pw, const void *key) {
    return !strcmp(pw->pw_name, key);
}

static int by_uid(const struct passwd *pw, const void *key) {
    return pw->pw_uid == *(const uid_t *)key;
}

int getpwnam_r(const char *name, struct passwd *pw, char *buf, size_t size,
               struct passwd **result) {
    return search(by_name, name, pw, buf, size, result);
}

int getpwuid_r(uid_t uid, struct passwd *pw, char *buf, size_t size,
               struct passwd **result) {
    return search(by_uid, &uid, pw, buf, size, result);
}

static struct passwd *static_search(int (*match)(const struct passwd *,
                                                 const void *),
                                    const void *key) {
    static struct passwd pw;
    static char *buf;
    static size_t size;
    struct passwd *result;
    while (1) {
        int err = search(match, key, &pw, buf, size, &result);
        if (err != ERANGE) {
            if (err) {
                errno = err;
            }
            return result;
        }
        size_t want = size ? 2 * size : 256;
        char *grow = realloc(buf, want);
        if (!grow) {
            return nullptr;
        }
        buf = grow;
        size = want;
    }
}

struct passwd *getpwnam(const char *name) {
    return static_search(by_name, name);
}

struct passwd *getpwuid(uid_t uid) { return static_search(by_uid, &uid); }

static FILE *ent;
static char *ent_line;
static size_t ent_cap;

void setpwent() {
    if (ent) {
        rewind(ent);
    }
}

void endpwent() {
    if (ent) {
        fclose(ent);
        ent = nullptr;
    }
}

struct passwd *getpwent() {
    static struct passwd pw;
    if (!ent && !(ent = fopen(PASSWD, "re"))) {
        return nullptr;
    }
    while (__db_line(ent, &ent_line, &ent_cap) == 0) {
        if (parse(ent_line, &pw) == 0) {
            return &pw;
        }
    }
    return nullptr;
}
