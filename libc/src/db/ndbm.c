#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <ndbm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAGIC   "orexdbm1"
#define DEAD    UINT32_MAX
#define MAX_REC (1U << 30)

struct ent {
    uint64_t off;
    uint32_t klen, dlen;
    uint32_t hash;
    int used;
};

struct __dbm {
    int fd, rdonly, err;
    char *path;
    struct ent *tab;
    size_t cap, n;
    uint64_t end, garbage;
    size_t iter;
    void *key, *val;
};

static uint32_t hash(const void *p, size_t n) {
    const unsigned char *s = p;
    uint32_t h = 2166136261U;
    for (size_t i = 0; i < n; i++) {
        h = (h ^ s[i]) * 16777619U;
    }
    return h;
}

static int read_at(DBM *db, void *buf, size_t n, uint64_t off) {
    for (size_t got = 0; got < n;) {
        ssize_t r =
            pread(db->fd, (char *)buf + got, n - got, (off_t)(off + got));
        if (r <= 0) {
            if (!r) {
                errno = EIO;
            }
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

static int write_at(int fd, const void *buf, size_t n, uint64_t off) {
    for (size_t put = 0; put < n;) {
        ssize_t r =
            pwrite(fd, (const char *)buf + put, n - put, (off_t)(off + put));
        if (r <= 0) {
            if (!r) {
                errno = EIO;
            }
            return -1;
        }
        put += (size_t)r;
    }
    return 0;
}

static int same_key(DBM *db, const struct ent *e, datum key, uint32_t h) {
    if (e->hash != h || e->klen != key.dsize) {
        return 0;
    }
    char small[256];
    char *buf = key.dsize <= sizeof(small) ? small : malloc(key.dsize);
    int eq = buf && !read_at(db, buf, key.dsize, e->off + 8) &&
             !memcmp(buf, key.dptr, key.dsize);
    if (buf != small) {
        free(buf);
    }
    return eq;
}

static struct ent *slot(DBM *db, datum key, uint32_t h) {
    size_t i = h & (db->cap - 1);
    while (db->tab[i].used && !same_key(db, &db->tab[i], key, h)) {
        i = (i + 1) & (db->cap - 1);
    }
    return &db->tab[i];
}

static int grow(DBM *db) {
    if ((db->n + 1) * 2 <= db->cap) {
        return 0;
    }
    size_t cap = db->cap ? db->cap * 2 : 64;
    struct ent *t = calloc(cap, sizeof(*t));
    if (!t) {
        return -1;
    }
    for (size_t i = 0; i < db->cap; i++) {
        if (db->tab[i].used) {
            size_t k = db->tab[i].hash & (cap - 1);
            while (t[k].used) {
                k = (k + 1) & (cap - 1);
            }
            t[k] = db->tab[i];
        }
    }
    free(db->tab);
    db->tab = t;
    db->cap = cap;
    return 0;
}

static void remove_slot(DBM *db, struct ent *e) {
    size_t i = (size_t)(e - db->tab);
    db->tab[i].used = 0;
    for (size_t j = (i + 1) & (db->cap - 1); db->tab[j].used;
         j = (j + 1) & (db->cap - 1)) {
        size_t home = db->tab[j].hash & (db->cap - 1);
        if (((j - home) & (db->cap - 1)) >= ((j - i) & (db->cap - 1))) {
            db->tab[i] = db->tab[j];
            db->tab[j].used = 0;
            i = j;
        }
    }
    db->n--;
}

static uint64_t rec_size(uint32_t klen, uint32_t dlen) {
    return 8 + (uint64_t)klen + (dlen == DEAD ? 0 : dlen);
}

static int index_record(DBM *db, uint64_t off, uint32_t klen, uint32_t dlen) {
    datum key = {malloc(klen ? klen : 1), klen};
    if (!key.dptr || read_at(db, key.dptr, klen, off + 8) || grow(db)) {
        free(key.dptr);
        return -1;
    }
    uint32_t h = hash(key.dptr, klen);
    struct ent *e = slot(db, key, h);
    free(key.dptr);
    if (e->used) {
        db->garbage += rec_size(e->klen, e->dlen);
        if (dlen == DEAD) {
            db->garbage += rec_size(klen, dlen);
            remove_slot(db, e);
            return 0;
        }
    } else if (dlen == DEAD) {
        db->garbage += rec_size(klen, dlen);
        return 0;
    } else {
        db->n++;
    }
    *e = (struct ent){off, klen, dlen, h, 1};
    return 0;
}

static int load(DBM *db) {
    struct stat st;
    if (fstat(db->fd, &st)) {
        return -1;
    }
    char magic[8];
    if (st.st_size == 0) {
        if (db->rdonly) {
            db->end = 0;
            return 0;
        }
        if (write_at(db->fd, MAGIC, 8, 0)) {
            return -1;
        }
        db->end = 8;
        return 0;
    }
    if (st.st_size < 8 || read_at(db, magic, 8, 0) || memcmp(magic, MAGIC, 8)) {
        errno = EINVAL;
        return -1;
    }
    uint64_t off = 8, size = (uint64_t)st.st_size;
    while (off + 8 <= size) {
        uint32_t hd[2];
        if (read_at(db, hd, 8, off)) {
            return -1;
        }
        uint64_t len = rec_size(hd[0], hd[1]);
        if (hd[0] > MAX_REC || (hd[1] != DEAD && hd[1] > MAX_REC) ||
            off + len > size) {
            break;
        }
        if (index_record(db, off, hd[0], hd[1])) {
            return -1;
        }
        off += len;
    }
    db->end = off;
    if (off < size && !db->rdonly) {
        ftruncate(db->fd, (off_t)off);
    }
    return 0;
}

DBM *dbm_open(const char *file, int flags, mode_t mode) {
    DBM *db = calloc(1, sizeof *db);
    if (!db) {
        return NULL;
    }
    size_t n = strlen(file);
    if (!(db->path = malloc(n + 4))) {
        free(db);
        return NULL;
    }
    memcpy(db->path, file, n);
    memcpy(db->path + n, ".db", 4);
    if ((flags & O_ACCMODE) == O_WRONLY) {
        flags = (flags & ~O_ACCMODE) | O_RDWR;
    }
    db->rdonly = (flags & O_ACCMODE) == O_RDONLY;
    db->fd = open(db->path, flags | O_CLOEXEC, mode);
    if (db->fd < 0 || load(db)) {
        int e = errno;
        if (db->fd >= 0) {
            close(db->fd);
        }
        free(db->tab);
        free(db->path);
        free(db);
        errno = e;
        return NULL;
    }
    return db;
}

void dbm_close(DBM *db) {
    close(db->fd);
    free(db->tab);
    free(db->path);
    free(db->key);
    free(db->val);
    free(db);
}

int dbm_error(DBM *db) { return db->err; }

int dbm_clearerr(DBM *db) {
    db->err = 0;
    return 0;
}

static struct ent *find(DBM *db, datum key) {
    if (!db->cap) {
        return NULL;
    }
    struct ent *e = slot(db, key, hash(key.dptr, key.dsize));
    return e->used ? e : NULL;
}

datum dbm_fetch(DBM *db, datum key) {
    struct ent *e = find(db, key);
    if (!e) {
        return (datum){NULL, 0};
    }
    void *v = malloc(e->dlen ? e->dlen : 1);
    if (!v || read_at(db, v, e->dlen, e->off + 8 + e->klen)) {
        free(v);
        db->err = 1;
        return (datum){NULL, 0};
    }
    free(db->val);
    db->val = v;
    return (datum){v, e->dlen};
}

static int append(DBM *db, datum key, const void *val, uint32_t dlen) {
    uint32_t hd[2] = {(uint32_t)key.dsize, dlen};
    uint64_t off = db->end;
    if (write_at(db->fd, hd, 8, off) ||
        write_at(db->fd, key.dptr, key.dsize, off + 8) ||
        (dlen != DEAD && write_at(db->fd, val, dlen, off + 8 + key.dsize))) {
        ftruncate(db->fd, (off_t)off);
        return -1;
    }
    db->end = off + rec_size(hd[0], dlen);
    return 0;
}

static void compact(DBM *db) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof tmp, "%s.tmp%d", db->path, (int)getpid());
    struct stat st;
    if (fstat(db->fd, &st)) {
        return;
    }
    int fd =
        open(tmp, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, st.st_mode & 07777);
    if (fd < 0) {
        return;
    }
    uint64_t *offs = malloc(db->cap * sizeof *offs);
    uint64_t off = 8;
    char *buf = NULL;
    int ok = offs && !write_at(fd, MAGIC, 8, 0);
    for (size_t i = 0; ok && i < db->cap; i++) {
        struct ent *e = &db->tab[i];
        if (!e->used) {
            continue;
        }
        uint64_t len = rec_size(e->klen, e->dlen);
        char *b = realloc(buf, len);
        ok = b && !read_at(db, b, len, e->off) && !write_at(fd, b, len, off);
        buf = b ? b : buf;
        offs[i] = off;
        off += len;
    }
    free(buf);
    if (ok && !fsync(fd) && !rename(tmp, db->path)) {
        for (size_t i = 0; i < db->cap; i++) {
            if (db->tab[i].used) {
                db->tab[i].off = offs[i];
            }
        }
        close(db->fd);
        db->fd = fd;
        db->end = off;
        db->garbage = 0;
    } else {
        close(fd);
        unlink(tmp);
    }
    free(offs);
}

static void maybe_compact(DBM *db) {
    if (db->garbage > 65536 && db->garbage > db->end - db->garbage) {
        compact(db);
    }
}

int dbm_store(DBM *db, datum key, datum content, int mode) {
    if (db->rdonly) {
        errno = EPERM;
        db->err = 1;
        return -1;
    }
    if (key.dsize > MAX_REC || content.dsize > MAX_REC ||
        (mode != DBM_INSERT && mode != DBM_REPLACE)) {
        errno = EINVAL;
        return -1;
    }
    struct ent *e = find(db, key);
    if (e && mode == DBM_INSERT) {
        return 1;
    }
    uint64_t off = db->end;
    if (grow(db) || append(db, key, content.dptr, (uint32_t)content.dsize)) {
        db->err = 1;
        return -1;
    }
    e = slot(db, key, hash(key.dptr, key.dsize));
    if (e->used) {
        db->garbage += rec_size(e->klen, e->dlen);
    } else {
        db->n++;
    }
    *e = (struct ent){off, (uint32_t)key.dsize, (uint32_t)content.dsize,
                      hash(key.dptr, key.dsize), 1};
    maybe_compact(db);
    return 0;
}

int dbm_delete(DBM *db, datum key) {
    if (db->rdonly) {
        errno = EPERM;
        db->err = 1;
        return -1;
    }
    struct ent *e = find(db, key);
    if (!e) {
        return -1;
    }
    if (append(db, key, NULL, DEAD)) {
        db->err = 1;
        return -1;
    }
    db->garbage +=
        rec_size(e->klen, e->dlen) + rec_size((uint32_t)key.dsize, DEAD);
    remove_slot(db, e);
    maybe_compact(db);
    return 0;
}

static datum key_at(DBM *db) {
    for (; db->iter < db->cap; db->iter++) {
        struct ent *e = &db->tab[db->iter];
        if (!e->used) {
            continue;
        }
        void *k = malloc(e->klen ? e->klen : 1);
        if (!k || read_at(db, k, e->klen, e->off + 8)) {
            free(k);
            db->err = 1;
            return (datum){NULL, 0};
        }
        free(db->key);
        db->key = k;
        db->iter++;
        return (datum){k, e->klen};
    }
    return (datum){NULL, 0};
}

datum dbm_firstkey(DBM *db) {
    db->iter = 0;
    return key_at(db);
}

datum dbm_nextkey(DBM *db) { return key_at(db); }
