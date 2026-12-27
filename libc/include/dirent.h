#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_ino_t
#define __NEED_off_t
#define __NEED_size_t
#define __NEED_ssize_t
#define __NEED_reclen_t
#include <bits/alltypes.h>

typedef struct __DIR DIR;

struct dirent {
    ino_t d_ino;
    off_t d_off;
    reclen_t d_reclen;
    unsigned char d_type;
    char d_name[256];
};

struct posix_dent {
    ino_t d_ino;
    off_t d_off;
    reclen_t d_reclen;
    unsigned char d_type;
    char d_name[];
};

#define DT_UNKNOWN 0
#define DT_FIFO    1
#define DT_CHR     2
#define DT_DIR     4
#define DT_BLK     6
#define DT_REG     8
#define DT_LNK     10
#define DT_SOCK    12
#define DT_MQ      16
#define DT_SEM     17
#define DT_SHM     18
#define DT_TMO     19

int alphasort(const struct dirent **a, const struct dirent **b);
int closedir(DIR *d);
int dirfd(DIR *d);
DIR *fdopendir(int fd);
DIR *opendir(const char *path);
ssize_t posix_getdents(int fd, void *buf, size_t size, int flags);
struct dirent *readdir(DIR *d);
int readdir_r(DIR *__restrict d, struct dirent *__restrict entry,
              struct dirent **__restrict result);
void rewinddir(DIR *d);
int scandir(const char *path, struct dirent ***list,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **));
void seekdir(DIR *d, long loc);
long telldir(DIR *d);

#ifdef __cplusplus
}
#endif
