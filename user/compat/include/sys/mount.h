#pragma once

#include_next <sys/mount.h>

#include <stdint.h>
#include <sys/types.h>

#define MFSNAMELEN 16
#define MNAMELEN   90
#define MNT_RDONLY 0x0001
#define MNT_LOCAL  0x1000

struct statfs {
    uint32_t f_flags;
    uint32_t f_bsize, f_iosize;
    uint64_t f_blocks, f_bfree;
    int64_t f_bavail;
    uint64_t f_files, f_ffree;
    int64_t f_favail;
    struct {
        int32_t val[2];
    } f_fsid;
    uid_t f_owner;
    char f_fstypename[MFSNAMELEN];
    char f_mntonname[MNAMELEN];
    char f_mntfromname[MNAMELEN];
};

int statfs(const char *path, struct statfs *buf);
int fstatfs(int fd, struct statfs *buf);
