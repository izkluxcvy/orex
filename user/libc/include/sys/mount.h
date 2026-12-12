#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#define MS_RDONLY  1
#define MS_NOSUID  2
#define MS_NODEV   4
#define MS_NOEXEC  8
#define MS_REMOUNT 32

#define MNT_FORCE  1
#define MNT_DETACH 2

#define BLKGETSIZE64 0x80081272
#define BLKSSZGET    0x1268
#define BLKFLSBUF    0x1261
#define BLKRRPART    0x125f

int mount(const char *source, const char *target, const char *type,
          unsigned long flags, const void *data);
int umount(const char *target);
int umount2(const char *target, int flags);

#ifdef __cplusplus
}
#endif
