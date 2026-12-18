#pragma once

#include_next <pwd.h>

#include <sys/cdefs.h>

#define _PW_BUF_LEN 1024

const char *user_from_uid(uid_t uid, int nouser);
int uid_from_user(const char *name, uid_t *uid);
int setpassent(int stayopen);
struct passwd *pw_dup(const struct passwd *pw);
#define _PW_NAME_LEN 31
