#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define __NEED_size_t
#define __NEED_gid_t
#include <bits/alltypes.h>

struct group {
    char *gr_name;
    char *gr_passwd;
    gid_t gr_gid;
    char **gr_mem;
};

void endgrent(void);
struct group *getgrent(void);
struct group *getgrgid(gid_t gid);
int getgrgid_r(gid_t gid, struct group *gr, char *buf, size_t size,
               struct group **result);
struct group *getgrnam(const char *name);
int getgrnam_r(const char *name, struct group *gr, char *buf, size_t size,
               struct group **result);
void setgrent(void);
int getgrouplist(const char *user, gid_t group, gid_t *groups, int *ngroups);
int initgroups(const char *user, gid_t group);

#ifdef __cplusplus
}
#endif
