#pragma once

#include_next <grp.h>

#include <sys/cdefs.h>

#define _GR_BUF_LEN 4096

const char *group_from_gid(gid_t gid, int nogroup);
int gid_from_group(const char *name, gid_t *gid);
int setgroupent(int stayopen);
