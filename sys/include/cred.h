#pragma once

#include <stdint.h>

typedef uint32_t uid_t;
typedef uint32_t gid_t;

#define NGROUPS_MAX 16

struct cred {
    uid_t ruid, euid, suid; // real, effective, saved
    gid_t rgid, egid, sgid;
    int group_count;
    gid_t groups[NGROUPS_MAX]; // supplementary
};

bool cred_is_in_group(const struct cred *cred, gid_t gid, bool use_real);

long sys_getuid();
long sys_geteuid();
long sys_getgid();
long sys_getegid();
long sys_setuid(long uid);
long sys_setgid(long gid);
long sys_setreuid(long ruid, long euid);
long sys_setregid(long rgid, long egid);
long sys_setresuid(long ruid, long euid, long suid);
long sys_setresgid(long rgid, long egid, long sgid);
long sys_getresuid(uid_t *user_real, uid_t *user_effective, uid_t *user_saved);
long sys_getresgid(gid_t *user_real, gid_t *user_effective, gid_t *user_saved);
long sys_getgroups(long size, gid_t *user_groups);
long sys_setgroups(long size, const gid_t *user_groups);
