#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_size_t
#define __NEED_mode_t
#include <bits/alltypes.h>

typedef struct {
    void *dptr;
    size_t dsize;
} datum;

typedef struct __dbm DBM;

#define DBM_INSERT  0
#define DBM_REPLACE 1

int dbm_clearerr(DBM *db);
void dbm_close(DBM *db);
int dbm_delete(DBM *db, datum key);
int dbm_error(DBM *db);
datum dbm_fetch(DBM *db, datum key);
datum dbm_firstkey(DBM *db);
datum dbm_nextkey(DBM *db);
DBM *dbm_open(const char *file, int flags, mode_t mode);
int dbm_store(DBM *db, datum key, datum content, int mode);

#ifdef __cplusplus
}
#endif
